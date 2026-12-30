#include "xr_boot.h"
#include "xr_cafe_platform.h"
#include "xr_ram_scalar.h"
#include "xr_kernel_data.h"
#include "xr_telemetry.h"
#include <coreinit/memdefaultheap.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <errno.h>
/* Upstream has 28 low mirrors (29 x 64 MiB) and a physical 64 MiB aperture.
 * The tiled/WC aperture is a second linear alias of RAM, as in upstream.
 * Native tiling/cache timing is not modeled. */
#define LOW_END UINT32_C(0x74000000)
#define PHYS_BASE UINT32_C(0x80000000)
#define PHYS_END UINT32_C(0x84000000)
#define WC_BASE UINT32_C(0xf0000000)
#define WC_END UINT32_C(0xf4000000)
static bool ram_range(uint32_t a,size_t n,uint32_t *off){
    uint64_t end=(uint64_t)a+n;
    if((a<LOW_END&&end<=LOW_END)||(a>=PHYS_BASE&&a<PHYS_END&&end<=PHYS_END)||(a>=WC_BASE&&a<WC_END&&end<=WC_END)){*off=a&(XR_RAM_BYTES-1);return true;}
    return false;
}
bool xr_memory_init(XrMemory *m){
    if(!m||m->ram)return false;
    uint8_t *p=MEMAllocFromDefaultHeapEx(XR_RAM_BYTES,4096);
    xr_boot_event("guest_ram",p,XR_RAM_BYTES);
    if(!p)return false;
    /* CafeOS application MEM2 effective range. Never accept MEM1/foreground. */
    uintptr_t a=(uintptr_t)p;if(a<0x10000000u||a>0x50000000u-XR_RAM_BYTES){MEMFreeToDefaultHeap(p);return false;}
    uint8_t *prot=xr_boot_calloc("ram_permissions",XR_RAM_BYTES/4096,1);if(!prot){MEMFreeToDefaultHeap(p);return false;}
    memset(p,0,XR_RAM_BYTES);memset(m,0,sizeof *m);m->ram=p;m->page_protect=prot;OSInitMutex(&m->mmio_alias_lock);xr_kernel_data_init(m);return true;
}
void xr_memory_shutdown(XrMemory *m){if(m){if(m->ram){volatile uint8_t *data=m->ram+XR_KERNEL_DATA_BASE;for(size_t i=0;i<XR_RAM_BYTES-XR_KERNEL_DATA_BASE;i++)data[i]=0;MEMFreeToDefaultHeap(m->ram);}free(m->persist_runs);free(m->page_protect);memset(m,0,sizeof *m);}}
void xr_memory_bind(XrMemory *m,XrMmioDevice nv2a,XrMmioDevice apu){if(m){m->nv2a=nv2a;m->apu=apu;}}
void xr_memory_bind_ports(XrMemory *m,XrPortBus ports){if(m)m->ports=ports;}
static bool port_width(uint16_t port,unsigned n){return (n==1||n==2||n==4)&&n<=0x10000u-port;}
bool xr_port_read(XrMemory *m,uint16_t p,unsigned n,uint32_t *v){
    uint64_t raw;if(!m||!v||!port_width(p,n)||!m->ports.read||!m->ports.read(m->ports.ctx,p,n,&raw))return false;
    *v=(uint32_t)raw&(UINT32_MAX>>(32-8*n));return true;
}
bool xr_port_write(XrMemory *m,uint16_t p,unsigned n,uint32_t v){
    return m&&port_width(p,n)&&m->ports.write&&m->ports.write(m->ports.ctx,p,n,v&(UINT32_MAX>>(32-8*n)));
}
bool xr_memory_access(XrMemory *m,uint32_t a,size_t n,unsigned access){
    uint32_t off;if(!m||!m->ram||!ram_range(a,n,&off))return false;
    if(!m->page_protect)return true;
    while(n){size_t chunk=4096-(off&4095);if(chunk>n)chunk=n;
        uint8_t p=__atomic_load_n(m->page_protect+off/4096,__ATOMIC_ACQUIRE);
        if((xr_ram_protection_rights(p)&access)!=access)return false;
        n-=chunk;off=(off+(uint32_t)chunk)&(XR_RAM_BYTES-1);
    }
    return true;
}
const uint8_t *xr_ram_read_span(XrMemory *m,uint32_t a,size_t n){
    uint32_t off;
    if(!m||!m->ram||!n||!ram_range(a,n,&off)||n>XR_RAM_BYTES-off||
       !xr_memory_access(m,a,n,XR_ACCESS_READ))return NULL;
    xr_kernel_data_refresh(m,off,n);
    return m->ram+off;
}
void *xr_ram_span(XrMemory *m,uint32_t a,size_t n){uint32_t off;if(!m||!m->ram||!ram_range(a,n,&off)||n>XR_RAM_BYTES-off||!xr_memory_access(m,a,n,XR_ACCESS_READ|XR_ACCESS_WRITE))return NULL;xr_kernel_data_refresh(m,off,n);return m->ram+off;}
static bool ram_copy(XrMemory *m,uint32_t a,void *p,size_t n,bool write){
    uint32_t off;if(!m||!m->ram||(!p&&n)||!ram_range(a,n,&off)||!xr_memory_access(m,a,n,write?XR_ACCESS_WRITE:XR_ACCESS_READ))return false;
    uint8_t *b=p;while(n){size_t chunk=XR_RAM_BYTES-off;if(chunk>n)chunk=n;if(write)memcpy(m->ram+off,b,chunk);else xr_kernel_data_copy_read(m,off,b,chunk);n-=chunk;b+=chunk;off=0;}return true;
}
bool xr_memory_ram_read(void *m,uint32_t a,void *p,size_t n){return ram_copy(m,a,p,n,false);}
bool xr_memory_ram_write(XrMemory *m,uint32_t a,const void *p,size_t n){return ram_copy(m,a,(void *)p,n,true);}
static bool size_ok(unsigned n){return n==1||n==2||n==4||n==8;}
/* MCPX PCI windows from upstream xbox_memory_layout.c and usb/ohci.h.
 * The NIC/AC97 windows are routed separately; register semantics belong
 * to their backend, not the page allocator. */
typedef struct {uint32_t base,size;XrMmioRegion region;} MmioRange;
static const MmioRange ranges[]={
    {XR_NV2A_BASE,0x1000000,XR_MMIO_NV2A},{XR_APU_BASE,0x80000,XR_MMIO_APU},
    {XR_AC97_BASE,0x10000,XR_MMIO_AC97},{XR_OHCI0_BASE,0x1000,XR_MMIO_OHCI0},
    {XR_OHCI1_BASE,0x1000,XR_MMIO_OHCI1},{XR_NIC_BASE,0x10000,XR_MMIO_NIC}};
static const MmioRange *mmio_range(uint32_t a,size_t n){
    if(!n||n>UINT32_MAX)return NULL;
    for(unsigned i=0;i<sizeof ranges/sizeof ranges[0];i++){
        const MmioRange *r=&ranges[i];
        if(a>=r->base&&(uint64_t)a+n<=(uint64_t)r->base+r->size)return r;
    }return NULL;
}
XrMmioRegion xr_memory_mmio_region(uint32_t a,size_t n){const MmioRange *r=mmio_range(a,n);return r?r->region:XR_MMIO_NONE;}
/* Keep the virtual range outside every RAM mirror and native device window.
 * Reserve whole pages but expose only the requested byte interval. */
#define ALIAS_PAGE 4096u
#define ALIAS_MASK (ALIAS_PAGE-1)
static uint32_t alias_begin(const XrMmioAlias *a){return a->va&~ALIAS_MASK;}
static uint32_t alias_end(const XrMmioAlias *a){return (a->va+a->size+ALIAS_MASK)&~ALIAS_MASK;}
bool xr_memory_map_mmio(XrMemory *m,uint32_t phys,uint32_t bytes,uint32_t protect,uint32_t *va){
    if(!m||!m->ram||!va||!mmio_range(phys,bytes))return false;
    uint32_t rights=protect&~0x600u; /* PAGE_NOCACHE / PAGE_WRITECOMBINE */
    if((rights!=2&&rights!=4)||((protect&0x600u)==0x600u))return false;
    uint32_t offset=phys&ALIAS_MASK,span=(offset+bytes+ALIAS_MASK)&~ALIAS_MASK;
    OSLockMutex(&m->mmio_alias_lock);
    unsigned slot=XR_MMIO_ALIAS_COUNT;
    for(unsigned i=0;i<XR_MMIO_ALIAS_COUNT;i++)if(!m->mmio_aliases[i].size){slot=i;break;}
    bool ok=false;
    if(slot<XR_MMIO_ALIAS_COUNT){
        uint32_t candidate=XR_MMIO_ALIAS_BASE;
        while(candidate<=XR_MMIO_ALIAS_END-span){
            uint32_t next=candidate;
            for(unsigned i=0;i<XR_MMIO_ALIAS_COUNT;i++){
                const XrMmioAlias *a=&m->mmio_aliases[i];
                if(a->size&&candidate<alias_end(a)&&candidate+span>alias_begin(a)&&alias_end(a)>next)next=alias_end(a);
            }
            if(next==candidate){
                *va=candidate+offset;
                m->mmio_aliases[slot]=(XrMmioAlias){*va,phys,bytes,rights};ok=true;break;
            }
            candidate=next;
        }
    }
    OSUnlockMutex(&m->mmio_alias_lock);return ok;
}
bool xr_memory_unmap_mmio(XrMemory *m,uint32_t va,uint32_t bytes){
    if(!m||!m->ram||!bytes)return false;
    OSLockMutex(&m->mmio_alias_lock);bool ok=false;
    for(unsigned i=0;i<XR_MMIO_ALIAS_COUNT;i++){
        XrMmioAlias *a=&m->mmio_aliases[i];
        if(a->va==va&&a->size==bytes){*a=(XrMmioAlias){0};ok=true;break;}
    }
    OSUnlockMutex(&m->mmio_alias_lock);return ok;
}
void xr_memory_reset_mmio(XrMemory *m){
    if(!m||!m->ram)return;
    OSLockMutex(&m->mmio_alias_lock);memset(m->mmio_aliases,0,sizeof m->mmio_aliases);OSUnlockMutex(&m->mmio_alias_lock);
}
static bool mmio_resolve(XrMemory *m,uint32_t a,size_t n,bool write,uint32_t *phys){
    if(!m||!n||n>UINT32_MAX)return false;
    if(a<XR_MMIO_ALIAS_BASE||a>=XR_MMIO_ALIAS_END){if(!mmio_range(a,n))return false;*phys=a;return true;}
    OSLockMutex(&m->mmio_alias_lock);bool ok=false;
    for(unsigned i=0;i<XR_MMIO_ALIAS_COUNT;i++){
        const XrMmioAlias *v=&m->mmio_aliases[i];
        if(v->size&&a>=v->va&&(uint64_t)a+n<=(uint64_t)v->va+v->size&&(!write||v->protect==4)){
            *phys=v->phys+(a-v->va);ok=true;break;
        }
    }
    OSUnlockMutex(&m->mmio_alias_lock);return ok;
}
XrMmioRegion xr_memory_resolved_mmio_region(XrMemory *m,uint32_t a,size_t n){
    uint32_t phys;return mmio_resolve(m,a,n,false,&phys)?xr_memory_mmio_region(phys,n):XR_MMIO_NONE;
}
static XrMmioDevice *region_device(XrMemory *m,XrMmioRegion r){
    if(!m)return NULL;
    switch(r){case XR_MMIO_NV2A:return &m->nv2a;case XR_MMIO_APU:return &m->apu;
    case XR_MMIO_AC97:return &m->ac97;case XR_MMIO_OHCI0:return &m->ohci0;
    case XR_MMIO_OHCI1:return &m->ohci1;case XR_MMIO_NIC:return &m->nic;default:return NULL;}
}
bool xr_memory_bind_device(XrMemory *m,XrMmioRegion r,XrMmioDevice d){XrMmioDevice *dst=region_device(m,r);if(!dst)return false;*dst=d;return true;}
static XrMmioDevice *device(XrMemory *m,uint32_t a,unsigned n,bool write,uint32_t *off){
    uint32_t phys;if(!mmio_resolve(m,a,n,write,&phys))return NULL;
    const MmioRange *r=mmio_range(phys,n);if(!r||(r->region!=XR_MMIO_NV2A&&r->region!=XR_MMIO_AC97&&r->region!=XR_MMIO_NIC&&(phys&(n-1))))return NULL;
    *off=phys-r->base;return region_device(m,r->region);
}
bool xr_memory_read(void *ctx,uint32_t a,void *p,size_t n){
    XrMemory *m=ctx;if(xr_memory_ram_read(m,a,p,n))return true;
    if(!m||!p||n>8||!size_ok((unsigned)n))return false;
    uint32_t off;uint64_t v;XrMmioDevice *d=device(m,a,(unsigned)n,false,&off);
    if(!d||!d->read||!d->read(d->ctx,off,(unsigned)n,&v))return false;
    for(unsigned i=0;i<n;i++)((uint8_t *)p)[i]=(uint8_t)(v>>(8*i));
    return true;
}
bool xr_memory_write(XrMemory *m,uint32_t a,const void *p,size_t n){
    if(xr_memory_ram_write(m,a,p,n))return true;
    if(!m||!p||n>8||!size_ok((unsigned)n))return false;
    uint32_t off;uint64_t v=0;XrMmioDevice *d=device(m,a,(unsigned)n,true,&off);
    if(!d||!d->write)return false;
    for(unsigned i=0;i<n;i++)v|=(uint64_t)((const uint8_t *)p)[i]<<(8*i);
    return d->write(d->ctx,off,(unsigned)n,v);
}
bool xr_guest_load(XrMemory *m,uint32_t a,unsigned n,uint64_t *value){
    if(!m||!value||!size_ok(n))return false;
    const uint8_t *p=xr_ram_scalar_ptr(m,a,n,XR_ACCESS_READ);if(p){*value=xr_ram_scalar_read(p,n);return true;}
    uint8_t b[8];if(xr_memory_read(m,a,b,n)){uint64_t v=0;for(unsigned i=0;i<n;i++)v|=(uint64_t)b[i]<<(8*i);*value=v;return true;}
    return false;
}
bool xr_guest_store(XrMemory *m,uint32_t a,unsigned n,uint64_t v){
    if(!m||!size_ok(n))return false;
    uint8_t *p=xr_ram_scalar_ptr(m,a,n,XR_ACCESS_WRITE);if(p){xr_ram_scalar_write(p,n,v);return true;}
    uint8_t b[8];for(unsigned i=0;i<n;i++)b[i]=(uint8_t)(v>>(8*i));return xr_memory_write(m,a,b,n);
}
/* Native PPC stack is separate from the guest RAM allocation. These
 * redzones are canaries, not hardware-protected virtual pages. */
#define HOST_STACK_REDZONE (64u*1024u)
#define HOST_STACK_CANARY 0xa7u
struct XrThread {OSThread thread;uint8_t *allocation,*stack;size_t stack_bytes;XrThreadEntry entry;void *arg;};
static bool host_redzones_ok(const XrThread *t){
    for(size_t i=0;i<HOST_STACK_REDZONE;i++)
        if(t->allocation[i]!=HOST_STACK_CANARY||t->stack[t->stack_bytes+i]!=HOST_STACK_CANARY)return false;
    return true;
}
static int thread_entry(int argc,void *argv){(void)argc;XrThread *t=argv;return t->entry(t->arg);}
XrThread *xr_thread_start_affinity(XrThreadEntry fn,void *arg,size_t n,int priority,uint32_t affinity){
    if(!fn||n<32768||n>8u*1024u*1024u||priority<0||priority>31||!affinity||(affinity&~OS_THREAD_ATTRIB_AFFINITY_ANY))return NULL;
    n=(n+31)&~(size_t)31;XrThread *t=MEMAllocFromDefaultHeapEx(sizeof *t,32);
    xr_boot_event("host_thread",t,sizeof *t);if(!t)return NULL;memset(t,0,sizeof *t);
    t->allocation=MEMAllocFromDefaultHeapEx((uint32_t)n+2*HOST_STACK_REDZONE,32);
    xr_boot_event("host_stack",t->allocation,n+2*HOST_STACK_REDZONE);if(!t->allocation){MEMFreeToDefaultHeap(t);return NULL;}
    t->stack=t->allocation+HOST_STACK_REDZONE;t->stack_bytes=n;t->entry=fn;t->arg=arg;
    memset(t->allocation,HOST_STACK_CANARY,HOST_STACK_REDZONE);memset(t->stack+n,HOST_STACK_CANARY,HOST_STACK_REDZONE);
    if(!OSCreateThread(&t->thread,thread_entry,0,t,t->stack+n,(uint32_t)n,priority,affinity)){MEMFreeToDefaultHeap(t->allocation);MEMFreeToDefaultHeap(t);return NULL;}
    OSResumeThread(&t->thread);return t;
}
XrThread *xr_thread_start(XrThreadEntry fn,void *arg,size_t n,int priority){
    return xr_thread_start_affinity(fn,arg,n,priority,OS_THREAD_ATTRIB_AFFINITY_ANY);
}
bool xr_thread_join(XrThread **tp,int *result){if(!tp||!*tp)return false;XrThread *t=*tp;if(OSGetCurrentThread()==&t->thread)return false;int code;if(!OSJoinThread(&t->thread,&code))return false;
    if(!host_redzones_ok(t)){xr_telemetry_note("telemetry=host_stack_redzone_corrupt");abort();}
    if(result)*result=code;
    MEMFreeToDefaultHeap(t->allocation);MEMFreeToDefaultHeap(t);*tp=NULL;return true;}
void xr_mutex_init(OSMutex *m){OSInitMutex(m);}void xr_mutex_lock(OSMutex *m){OSLockMutex(m);}void xr_mutex_unlock(OSMutex *m){OSUnlockMutex(m);}
uint64_t xr_monotonic_ns(void){uint64_t t=(uint64_t)OSGetSystemTime(),hz=OSTimerClockSpeed;return (t/hz)*UINT64_C(1000000000)+(t%hz)*UINT64_C(1000000000)/hz;}
void xr_sleep_ns(uint64_t ns){if(!ns)return;uint64_t hz=OSTimerClockSpeed;while(ns){uint64_t chunk=ns>UINT64_C(1000000000)?UINT64_C(1000000000):ns;uint64_t ticks=(chunk*hz+999999999)/1000000000;OSSleepTicks((OSTime)ticks);ns-=chunk;}}
FILE *xr_file_open(const char *p,const char *mode){return p&&mode?fopen(p,mode):NULL;}
bool xr_file_read(FILE *f,void *p,size_t n,size_t *done){if(done)*done=0;if(!f||(!p&&n))return false;if(!n)return true;size_t r=fread(p,1,n,f);if(done)*done=r;return !ferror(f);}
bool xr_file_write(FILE *f,const void *p,size_t n,size_t *done){if(done)*done=0;if(!f||(!p&&n))return false;if(!n)return true;size_t r=fwrite(p,1,n,f);if(done)*done=r;return r==n&&!ferror(f);}
bool xr_file_seek(FILE *f,int64_t off,int origin){if(!f||off<LONG_MIN||off>LONG_MAX)return false;return fseek(f,(long)off,origin)==0;}
bool xr_file_close(FILE *f){return f&&fclose(f)==0;}
