#include "xr_worker_lifecycle.h"
#include "xr_boot.h"
#include "recomp_types.h"
#include "xr_nt_guest.h"
#include "xr_telemetry.h"
#include "xr_nv2a_port.h"
#include "xr_ohci.h"
#include "xr_ac97.h"
#include "xr_apu_mmio.h"
#include <inttypes.h>
#include <coreinit/time.h>
#include <stdarg.h>
#include <setjmp.h>
#include <coreinit/event.h>
#include <coreinit/mutex.h>
#include <coreinit/fastmutex.h>

ptrdiff_t g_xbox_mem_offset;
uint32_t g_xbox_code_lo,g_xbox_code_hi;
volatile uint32_t g_icall_trace[ICALL_TRACE_SIZE];
volatile uint32_t g_icall_trace_idx;
volatile uint64_t g_icall_count;
static XrMemory *image_owner;
/* Use the CafeOS scheduler on contention. A one-microsecond retry loop
 * could repeatedly wake the observer ahead of the guest holding the gate. */
static OSFastMutex trace_gate;
__attribute__((constructor)) static void trace_init(void){
    OSFastMutex_Init(&trace_gate,"xr_icall_trace");
}
/* A bounded number of unique diagnostic addresses per image avoids flooding
 * the console. These helpers never change the guest stack or registers. */
static uint32_t logged[2][32];
static unsigned logged_count[2];
static void trace_lock(void){OSFastMutex_Lock(&trace_gate);}
static void trace_unlock(void){OSFastMutex_Unlock(&trace_gate);}
static void trace_reset(void){
    trace_lock();g_icall_count=0;g_icall_trace_idx=0;
    for(unsigned i=0;i<ICALL_TRACE_SIZE;i++)g_icall_trace[i]=0;
    memset(logged_count,0,sizeof logged_count);trace_unlock();
}
bool xr_recomp_image_available(void){return image_owner==NULL;}
bool xr_recomp_publish_image(XrMemory *mem,uint32_t lo,uint32_t hi){
    if(image_owner||!mem||!mem->ram||!lo||lo>=hi||hi>XR_RAM_BYTES)return false;
    trace_reset();image_owner=mem;g_xbox_mem_offset=(ptrdiff_t)(uintptr_t)mem->ram;
    g_xbox_code_lo=lo;g_xbox_code_hi=hi;return true;
}
void xr_recomp_clear_image(XrMemory *mem){
    if(!mem||image_owner!=mem)return;
    g_xbox_code_hi=0;g_xbox_code_lo=0;g_xbox_mem_offset=0;image_owner=NULL;trace_reset();
}
static void trace_record(uint32_t va,XrGuestThread *t,uint32_t host_sp){
    trace_lock();uint32_t i=g_icall_trace_idx;
    g_icall_trace[i&(ICALL_TRACE_SIZE-1)]=va;g_icall_trace_idx=i+1;
    g_icall_count=g_icall_count+1;trace_unlock();xr_telemetry_icall(va,t->frame.esp,t->kthread,host_sp);
}
static void trace_copy_locked(XrIcallTrace *out){
    out->count=g_icall_count;out->index=g_icall_trace_idx;
    for(unsigned i=0;i<ICALL_TRACE_SIZE;i++)out->targets[i]=g_icall_trace[i];
}
void xr_recomp_trace_snapshot(XrIcallTrace *out){
    if(!out)return;
    trace_lock();trace_copy_locked(out);trace_unlock();
}
bool xr_recomp_trace_try_snapshot(XrIcallTrace *out){
    if(!out||!OSFastMutex_TryLock(&trace_gate))return false;
    trace_copy_locked(out);trace_unlock();return true;
}
static void trace_log(unsigned kind,uint32_t va){
    bool emit=false;trace_lock();unsigned n=logged_count[kind];
    if(n<32){unsigned i=0;while(i<n&&logged[kind][i]!=va)i++;
        if(i==n){logged[kind][n]=va;logged_count[kind]=n+1;emit=true;}}
    trace_unlock();
    if(emit)fprintf(stderr,"ICALL %s: %08" PRIx32 "\n",kind?"unresolved":"not code",va);
}
void recomp_icall_not_code_log(uint32_t va){trace_log(0,va);}
void recomp_icall_fail_log(uint32_t va){trace_log(1,va);}

#define SLOT OS_THREAD_SPECIFIC_11
uint32_t *xr_hot_thread_counter(void){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    return c?&c->hot_accounted:NULL;
}
#define GUEST_SLOT OS_THREAD_SPECIFIC_10
#define XR_WORKERS 32u
typedef struct XrWorkerJob XrWorkerJob;
struct XrWorkerGroup {OSMutex lock;bool closing;XrWorkerJob *jobs[XR_WORKERS];};
struct XrWorkerJob {
    struct XrWorkerGroup *group;XrThread *host;XrGuestThread guest;XrImports *imports;XrIcallTable *calls;
    uint32_t routine,args[2],key;OSEvent ready,go;bool attached,run,ended,canceled;
};
static void join_workers(struct XrWorkerGroup *g){
    if(!g)return;
    OSLockMutex(&g->lock);g->closing=true;OSUnlockMutex(&g->lock);
    for(unsigned i=0;i<XR_WORKERS;i++)if(g->jobs[i]){
        XrWorkerJob *j=g->jobs[i];xr_nt_thread_cancel_start(j->imports->nt,j->key,&j->go);
    }
    for(unsigned i=0;i<XR_WORKERS;i++)if(g->jobs[i]){
        XrWorkerJob *j=g->jobs[i];if(!xr_thread_join(&j->host,NULL))abort();free(j);
    }
    free(g);
}
bool xr_recomp_attach(CPUContext *c,XrGuestThread *t,XrImports *r,XrIcallTable *calls){
    if(!c||!t||!t->fs||!r||r->memory!=t->memory||OSGetThreadSpecific(SLOT))return false;
    if(!r->nt||!xr_guest_attach(t,GUEST_SLOT))return false;
    if(xr_nt_thread_register(r->nt,t->kthread)!=XR_NT_OK){xr_guest_detach(t,GUEST_SLOT);return false;}
    memset(c,0,sizeof *c);c->thread=t;c->imports=r;c->calls=calls;c->fp_control_word=0x37f;c->mxcsr=0x1f80;
    if(t->memory&&t->memory->ram){
        c->scalar_ram=t->memory->ram;
        c->scalar_rights=t->memory->page_protect;
    }
    OSSetThreadSpecific(SLOT,c);return true;
}
bool xr_recomp_quiesce_workers(void){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    if(!c||c->worker_child||c->in_dpc||c->termination)return false;
    join_workers(c->workers);c->workers=NULL;return true;
}
bool xr_recomp_drain_workers(bool (*stop)(void)){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    if(!c||c->worker_child||c->in_dpc||c->termination)return false;
    struct XrWorkerGroup *g=c->workers;if(!g)return true;
    bool ok=true;
    for(;;){
        if((stop&&stop())||xr_nt_shutdown_pending(c->imports->nt)){
            xr_nt_request_shutdown(c->imports->nt);join_workers(g);break;
        }
        OSLockMutex(&g->lock);bool live=false;
        for(unsigned i=0;i<XR_WORKERS;i++){
            XrWorkerJob *j=g->jobs[i];if(!j)continue;
            if(!__atomic_load_n(&j->ended,__ATOMIC_ACQUIRE)){live=true;continue;}
            int code=0;if(!xr_thread_join(&j->host,&code))abort();
            if((uint32_t)code==0xc0000005u)ok=false;
            free(j);g->jobs[i]=NULL;
        }
        if(!live)g->closing=true;
        OSUnlockMutex(&g->lock);
        if(!live){free(g);break;}
        if(!ok)xr_nt_request_shutdown(c->imports->nt);
        xr_sleep_ns(1000000);
    }
    c->workers=NULL;return ok;
}
bool xr_recomp_set_mxcsr(uint32_t value,uint32_t instruction_va){
    if(value&0xffff0000u){recomp_unimpl("ldmxcsr reserved bits (guest #GP not modeled)",instruction_va);return false;}
    xr_recomp_current()->mxcsr=value;return true;
}
/* Only this worker reads its precise fault address. Heartbeats use a
 * separate atomic snapshot so they never touch a live CPUContext. */
static void publish_targets(CPUContext *c){
    if(!c->pending_targets)return;
    xr_telemetry_thread_batch(c->thread->kthread,c->last_guest_va,
                              c->thread->frame.esp,c->pending_targets);
    c->pending_targets=0;
}
bool xr_recomp_detach(CPUContext *c){
    if(!c||OSGetThreadSpecific(SLOT)!=c||xr_guest_current(GUEST_SLOT)!=c->thread)return false;
    publish_targets(c);
    if(xr_nt_thread_unregister(c->imports->nt,c->thread->kthread)!=XR_NT_OK)return false;
    OSSetThreadSpecific(SLOT,NULL);
    xr_guest_detach(c->thread,GUEST_SLOT);
    if(!c->worker_child)join_workers(c->workers);
    c->workers=NULL;
    return true;
}
CPUContext *xr_recomp_current(void){CPUContext *c=OSGetThreadSpecific(SLOT);if(!c)abort();return c;}
uint32_t *xr_recomp_reg(unsigned reg){
    XrGuestThread *t=xr_recomp_current()->thread;
    switch(reg){case XR_REG_EAX:return &t->frame.eax;case XR_REG_ECX:return &t->ecx;case XR_REG_EDX:return &t->frame.edx;
    case XR_REG_ESP:return &t->frame.esp;case XR_REG_EBX:return &t->ebx;case XR_REG_ESI:return &t->esi;
    case XR_REG_EDI:return &t->edi;case XR_REG_EBP:return &t->ebp;case XR_REG_FS:return &t->fs;case XR_REG_EFLAGS:return &t->eflags;default:abort();}
}
/* A fault unwinds only the current translated-call boundary. Kernel
 * callbacks have their own boundary so their native lock cleanup runs. */
static void memory_fault(uint32_t a,size_t n,bool write,const char *kind){
    CPUContext *c=xr_recomp_current();XrGuestThread *t=c->thread;c->memory_fault=true;
    publish_targets(c);
    xr_telemetry_mem_fault(t->memory,a,n,write,c->last_guest_va,t->frame.esp,t->kthread,t->stack,t->stack+t->stack_size,kind);
    if(c->memory_boundary)longjmp(*(jmp_buf *)c->memory_boundary,1);
    /* A raw pointer cannot safely return a substitute buffer of unknown
     * extent. Outside a translated entry use fail-fast rather than NULL. */
    if(!strcmp(kind,"span")||!strcmp(kind,"host_span"))abort();
}
static bool guest_address(uint32_t a,size_t n){return a>=4096&&n&&(uint64_t)a+n<=UINT64_C(0x100000000);}
static const char *access_kind(uint32_t a){
    return xr_memory_resolved_mmio_region(xr_recomp_current()->thread->memory,a,1)!=XR_MMIO_NONE?"mmio":"ram";
}
uint64_t xr_recomp_load(uint32_t a,unsigned n){
    uint64_t v=0;if(!guest_address(a,n)||!xr_guest_load(xr_recomp_current()->thread->memory,a,n,&v))memory_fault(a,n,false,access_kind(a));return v;
}
void xr_recomp_store(uint32_t a,unsigned n,uint64_t v){
    if(!guest_address(a,n)||!xr_guest_store(xr_recomp_current()->thread->memory,a,n,v))memory_fault(a,n,true,access_kind(a));
}
void xr_recomp_direct_target_ctx(CPUContext *c,uint32_t a){
    c->last_guest_va=a;
    if(__builtin_expect(++c->pending_targets==128,0))publish_targets(c);
}
void xr_recomp_direct_target(uint32_t a){xr_recomp_direct_target_ctx(xr_recomp_current(),a);}
void *xr_recomp_ram(uint32_t a,size_t n){
    void *p=guest_address(a,n)?xr_ram_span(xr_recomp_current()->thread->memory,a,n):NULL;
    if(!p){memory_fault(a,n,true,"span");}return p;
}
void *xr_recomp_host_span(uintptr_t p,size_t n){
    uintptr_t base=(uintptr_t)xr_recomp_current()->thread->memory->ram;
    if(!base||p<base||p-base>=XR_RAM_BYTES||n>XR_RAM_BYTES-(p-base)||!guest_address((uint32_t)(p-base),n)||
       !xr_memory_access(xr_recomp_current()->thread->memory,(uint32_t)(p-base),n,XR_ACCESS_READ|XR_ACCESS_WRITE))
        memory_fault(p>=base&&p-base<XR_RAM_BYTES?(uint32_t)(p-base):UINT32_MAX,n,true,"host_span");
    return (void *)p;
}
/* REP can cross a page, encounter MMIO or feed its own writes back to
 * the source. Batch only complete elements of the current RAM page.
 * A short tail still executes one precise, faultable bus operation. */
static unsigned rep_span(uint32_t a,unsigned width,bool back){
    unsigned off=a&4095;
    if(off>4096-width)return 0;
    return back?off/width+1:(4096-off)/width;
}
void xr_recomp_rep_move(unsigned n){
    CPUContext *c=xr_recomp_current();if(n!=1&&n!=2&&n!=4)return;
    XrGuestThread *t=c->thread;
    while(t->ecx){
        uint32_t src=t->esi,dst=t->edi;
        unsigned count=rep_span(src,n,c->df),space=rep_span(dst,n,c->df);
        if(count>space)count=space;
        if(count>t->ecx)count=t->ecx;
        uint8_t *p=count&&src>=4096?xr_ram_scalar_ptr(t->memory,src,1,XR_ACCESS_READ):NULL;
        uint8_t *q=p&&dst>=4096?xr_ram_scalar_ptr(t->memory,dst,1,XR_ACCESS_WRITE):NULL;
        if(q){
            unsigned bytes=count*n,shift=c->df?bytes-n:0;
            p-=shift;q-=shift;
            /* Compare physical addresses so the cached and WC aliases
             * observe the same directional overlap as the guest. */
            if((!c->df&&q>p&&q<p+bytes)||(c->df&&p>q&&p<q+bytes)){
                for(unsigned i=0;i<bytes;i+=n){
                    unsigned j=c->df?bytes-n-i:i;
                    uint8_t tmp[4];memcpy(tmp,p+j,n);memcpy(q+j,tmp,n);
                }
            }else memmove(q,p,bytes);
        }else{
            uint64_t v=xr_recomp_load(src,n);if(c->memory_fault)return;
            xr_recomp_store(dst,n,v);if(c->memory_fault)return;
            count=1;
        }
        unsigned delta=count*n;
        t->esi+=c->df?-delta:delta;t->edi+=c->df?-delta:delta;t->ecx-=count;
    }
}
void xr_recomp_rep_store(unsigned n){
    CPUContext *c=xr_recomp_current();if(n!=1&&n!=2&&n!=4)return;
    XrGuestThread *t=c->thread;
    while(t->ecx){
        uint32_t dst=t->edi;
        unsigned count=rep_span(dst,n,c->df);
        if(count>t->ecx)count=t->ecx;
        uint8_t *p=count&&dst>=4096?xr_ram_scalar_ptr(t->memory,dst,1,XR_ACCESS_WRITE):NULL;
        if(p){
            if(c->df)p-=(count-1)*n;
            if(n==1||!t->frame.eax)memset(p,(uint8_t)t->frame.eax,count*n);
            else if(n==2){
                uint16_t v=__builtin_bswap16(t->frame.eax);
                for(unsigned i=0;i<count;i++)memcpy(p+2*i,&v,2);
            }else{
                uint32_t v=__builtin_bswap32(t->frame.eax);
                for(unsigned i=0;i<count;i++)memcpy(p+4*i,&v,4);
            }
        }else{
            xr_recomp_store(dst,n,t->frame.eax);if(c->memory_fault)return;
            count=1;
        }
        unsigned delta=count*n;
        t->edi+=c->df?-delta:delta;t->ecx-=count;
    }
}
/* Serialize explicit LOCK helpers including cross-word/64-bit cases.
 * Aligned, single-word operations additionally use hardware CAS, so they
 * are indivisible against native aligned word stores. Cross-word operations
 * are atomic relative to other helpers only, not unsynchronized MEM stores. */
/* A polling waiter can repeatedly preempt the guest that owns the
 * gate. Let CafeOS schedule the owner. Keep address validation and any
 * guest faults outside the gate. No callbacks run in this critical section. */
static OSMutex atomic_gate;
__attribute__((constructor)) static void atomic_gate_init(void){
    OSInitMutex(&atomic_gate);
}
static uint64_t replacement(unsigned op,uint64_t old,uint64_t c,uint64_t v,uint64_t mask){
    switch(op){case XR_AT_ADD:return (old+v)&mask;case XR_AT_OR:return (old|v)&mask;case XR_AT_AND:return old&v;
    case XR_AT_XOR:return (old^v)&mask;case XR_AT_XCHG:return v;case XR_AT_CAS:return old==c?v:old;default:abort();}
}
uint64_t xr_recomp_atomic(uintptr_t p,unsigned n,unsigned op,uint64_t c,uint64_t v){
    if(n!=1&&n!=2&&n!=4&&n!=8)abort();
    uint8_t *bytes=xr_recomp_host_span(p,n);
    uint64_t mask=n==8?UINT64_MAX:((UINT64_C(1)<<(8*n))-1);c&=mask;v&=mask;
    OSLockMutex(&atomic_gate);
    uint64_t old;
    unsigned offset=(unsigned)(p&3);
    if(n<=4&&offset+n<=4){
        uint32_t *word=(uint32_t *)(p&~(uintptr_t)3);
        uint32_t raw=__atomic_load_n(word,__ATOMIC_SEQ_CST);
        unsigned shift=offset*8;uint32_t field_mask=(uint32_t)mask<<shift;
        for(;;){uint32_t little=__builtin_bswap32(raw);old=(little>>shift)&mask;
            uint32_t next=(little&~field_mask)|((uint32_t)replacement(op,old,c,v,mask)<<shift);
            uint32_t desired=__builtin_bswap32(next);
            if(__atomic_compare_exchange_n(word,&raw,desired,false,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST))break;}
    }else{
        old=0;for(unsigned i=0;i<n;i++)old|=(uint64_t)bytes[i]<<(8*i);
        uint64_t next=replacement(op,old,c,v,mask);
        for(unsigned i=0;i<n;i++)bytes[i]=(uint8_t)(next>>(8*i));
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
    }
    OSUnlockMutex(&atomic_gate);return old;
}
uint32_t xbox_MmioLoad(uint32_t a,int n){return (uint32_t)xr_recomp_load(a,(unsigned)n);}
void xbox_MmioStore(uint32_t a,uint32_t v,int n){xr_recomp_store(a,(unsigned)n,v);}
/* Fallible native callers need their own fault boundary, including
 * callbacks invoked under kernel locks. A mandatory translated call
 * already propagates a memory fault to the nearest enclosing boundary. */
static bool dispatch_guarded(CPUContext *c,uint32_t a){
    jmp_buf boundary;
    void *prior=c->memory_boundary;
    c->memory_boundary=&boundary;
    bool ok;
    if(setjmp(boundary)==0)ok=xr_icall(c->calls,c->imports,c->thread,a);
    else ok=false;
    c->memory_boundary=prior;
    return ok;
}
static bool try_call(CPUContext *c,uint32_t a,bool mandatory){
    XrGuestThread *t=c->thread;uint32_t sp=t->frame.esp;
    uint32_t host_sp=OSGetStackPointer();trace_record(a,t,host_sp);
    OSThread *host=OSGetCurrentThread();
    uintptr_t low=(uintptr_t)host->stackEnd,high=(uintptr_t)host->stackStart;
    if(host_sp&&low&&high>low&&(host_sp<low||host_sp>high||host_sp-low<16384u)){
        xr_telemetry_note("telemetry=host_stack_fault target=%08x host_sp=%08x low=%08x high=%08x kthread=%08x",a,host_sp,(uint32_t)low,(uint32_t)high,t->kthread);return false;
    }
    uint32_t top=t->stack+t->stack_size;
    if(sp<t->stack||sp>top){
        xr_telemetry_note("telemetry=guest_stack_fault target=%08x esp=%08x base=%08x top=%08x kthread=%08x",a,sp,t->stack,top,t->kthread);return false;
    }
    /* A translated indirect RET may explicitly dispatch the sentinel after
       consuming the stack word. It is never a real guest executable address. */
    if(a==XR_ENTRY_RETURN_SENTINEL){
        uint64_t word;
        if(!c->termination||c->in_dpc||sp!=c->entry_return_sp||!c->entry_return_slot||
           !xr_guest_load(t->memory,c->entry_return_slot,4,&word)||word!=a)return false;
        c->exit_status=0;longjmp(*(jmp_buf *)c->termination,1);
    }
    /* Generated caller pushes guest return VA. Kernel dispatch expects arg0;
       native translated callbacks receive the original stack and own their RET. */
    if(top-sp<4||(!xr_ram_scalar_ptr(t->memory,sp,4,XR_ACCESS_READ|XR_ACCESS_WRITE)&&
                  !xr_ram_span(t->memory,sp,4)))return false;
    bool kernel=a>=0xfe000000u&&a<0xfe004000u&&!(a&3);
    if(image_owner==t->memory&&!kernel&&(a<g_xbox_code_lo||a>=g_xbox_code_hi)){
        recomp_icall_not_code_log(a);return false;
    }
    if(kernel)t->frame.esp+=4;
    bool dispatched;
    if(kernel){
        /* Do not charge a sleeping or blocked kernel wait to its caller.
         * Any nested callback still reports its own guest work. */
#if XR_PROFILE_TOP10
        uint32_t before=c->hot_accounted,start=xr_hot_clock();
#endif
        dispatched=xr_icall(c->calls,c->imports,t,a);
#if XR_PROFILE_TOP10
        c->hot_accounted=before+(xr_hot_clock()-start);
#endif
    }
    else{
        c->last_guest_va=a;
        dispatched=mandatory&&c->memory_boundary?
            xr_icall(c->calls,c->imports,t,a):dispatch_guarded(c,a);
    }
    if(c->memory_fault){if(kernel)t->frame.esp=sp;return false;}
    if(dispatched){
        if(t->frame.esp<t->stack||t->frame.esp>top){
            xr_telemetry_note("telemetry=guest_stack_fault target=%08x esp=%08x base=%08x top=%08x kthread=%08x",a,t->frame.esp,t->stack,top,t->kthread);return false;
        }
        unsigned ordinal=(a-0xfe000000u)/4;
        if(kernel&&(ordinal==161||ordinal==238||ordinal==99||ordinal==158||ordinal==159||ordinal==233||ordinal==234||ordinal==235))return xr_recomp_pump_dpcs();
        return true;
    }
    if(kernel)t->frame.esp=sp;
    recomp_icall_fail_log(a);
    return false;
}
/* Nested guest callbacks restore the interrupted register file and VA,
 * but their accounting is cumulative even across a batch publication. */
static inline void restore_callback(CPUContext *c,CPUContext *saved){
    saved->hot_accounted=c->hot_accounted;
    saved->pending_targets=c->pending_targets;
    *c=*saved;
}
bool xr_recomp_pump_dpcs(void){
    CPUContext *c=xr_recomp_current();XrGuestThread *t=c->thread;
    uint64_t irql=0;if(!xr_fs_load(c->thread,0x24,1,&irql))return false;if(irql>=2||c->in_dpc||!xr_are_interrupts_enabled())return true;
    XrNt *nt=c->imports->nt;if(!xr_nt_dpc_begin(nt))return true;
    XrDpcCall call;bool ok=true;
    for(unsigned i=0;i<32&&xr_nt_dpc_next(nt,&call);i++){
        CPUContext saved=*c;XrGuestThread original=*t;c->in_dpc=true;xr_fs_store(t,0x24,1,2);uint32_t sp=t->frame.esp;
        if(sp<20||sp-20<t->stack||sp>t->stack+t->stack_size||!xr_ram_span(t->memory,sp-20,20))ok=false;
        else{
            const uint32_t args[]={0,call.address,call.context,call.arg1,call.arg2};
            for(unsigned j=0;j<5;j++)xr_guest_store(t->memory,sp-20+j*4,4,args[j]);
            t->frame.esp=sp-20;
            ok=xr_recomp_try_icall(call.routine)&&t->frame.esp==sp;
        }
        bool mem_failed=c->memory_fault;*t=original;restore_callback(c,&saved);c->memory_fault|=mem_failed;xr_fs_store(t,0x24,1,irql);xr_nt_dpc_finish(nt,call.address);
        if(!ok)break;
    }
    xr_nt_dpc_end(nt);return ok;
}
/* A connected device interrupt is serviced cooperatively on a guest worker
 * during a blocking wait. Preserve the interrupted CPU state; ISR owns ACK.
 * GPU uses Xbox bus interrupt level 3 (HalGetInterruptVector mapping).
 * This is not asynchronous preemption of arbitrary translated instructions. */
bool xr_recomp_wait_can_pump(XrNt *nt){
    CPUContext *c=OSGetThreadSpecific(SLOT);uint64_t irql;
    return c&&c->calls&&c->imports&&c->imports->nt==nt&&xr_nv2a_is_bound(c->thread->memory)&&
        !c->in_dpc&&xr_are_interrupts_enabled()&&xr_fs_load(c->thread,0x24,1,&irql)&&irql<2;
}
bool xr_recomp_wait_pump(XrNt *nt);
int xr_are_interrupts_enabled(void){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    return !c||!c->thread||(c->thread->eflags&0x200u)!=0;
}
bool xr_dispatch_pending_irq(void){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    if(!c||!c->imports||!xr_are_interrupts_enabled())return true;
    return xr_recomp_wait_pump(c->imports->nt);
}
void xr_set_interrupts_enabled(int enabled){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    if(!c||!c->thread)return;
    if(!enabled){c->thread->eflags&=~0x200u;return;}
    c->thread->eflags|=0x200u;
    /* A device maintains its pending level while IF is clear. Re-evaluate
     * it at the next cooperative enable boundary, never inside an ISR/DPC
     * or at elevated IRQL. No privileged Wii U instruction is executed. */
    if(!xr_dispatch_pending_irq()){
        c->memory_fault=true;
        if(c->memory_boundary)longjmp(*(jmp_buf *)c->memory_boundary,1);
        abort();
    }
}
/* MCPX interrupt lines: APU VP/GP uses vector 5, AC97 vector 6.
 * OHCI owns vector 1/9 independently of APU notifications. */
static bool device_irq_pending(XrMemory *m,unsigned vector){
    switch(vector){
    case 3:return xr_nv2a_irq_pending(m);
    case 5:return xr_apu_irq_pending(m);
    case 6:return xr_ac97_irq_pending(m);
    case 1:case 9:return xr_ohci_irq_pending(m,vector);
    default:return false;
    }
}
bool xr_recomp_wait_pump(XrNt *nt){
    if(!xr_recomp_wait_can_pump(nt))return true;
    CPUContext *c=OSGetThreadSpecific(SLOT);XrGuestThread *t=c->thread;
    const unsigned vectors[]={3,1,9,5,6};for(unsigned vi=0;vi<sizeof vectors/sizeof vectors[0];vi++){unsigned vector=vectors[vi];if(!device_irq_pending(t->memory,vector))continue;
        unsigned cursor=0;XrInterruptCall call;
        while(xr_nt_interrupt_next(nt,vector,&cursor,&call)){
            if(!device_irq_pending(t->memory,vector)){xr_nt_interrupt_leave(nt);break;}
            uint64_t old=0;uint32_t sp=t->frame.esp;
            if(!xr_fs_load(t,0x24,1,&old)||old>=call.irql||
               !xr_icall_has_target(c->calls,call.routine)||sp<12||sp-12<t->stack||
               sp>t->stack+t->stack_size||!xr_ram_span(t->memory,sp-12,12)){
                xr_nt_interrupt_leave(nt);return false;
            }
            CPUContext saved=*c;XrGuestThread original=*t;c->in_dpc=true;
            xr_fs_store(t,0x24,1,call.irql);
            bool ok=xr_guest_store(t->memory,sp-12,4,0)&&
                xr_guest_store(t->memory,sp-8,4,call.address)&&
                xr_guest_store(t->memory,sp-4,4,call.context);
            t->frame.esp=sp-12;
            ok=ok&&xr_recomp_try_icall(call.routine)&&t->frame.esp==sp;
            bool handled=(t->frame.eax&255)!=0,failed=c->memory_fault;
            *t=original;restore_callback(c,&saved);c->memory_fault|=failed;xr_fs_store(t,0x24,1,old);
            xr_nt_interrupt_leave(nt);
            if(!ok){xr_telemetry_note("telemetry=device_irq_failed vector=%u routine=%08x",vector,call.routine);return false;}
            if(handled)break;
        }
    }
    return xr_recomp_pump_dpcs();
}
/* An explicit entry boundary owns the non-returning system-thread exit.
 * No OSExitThread is performed until C-side ownership has been unwound. */
bool xr_recomp_run_entry(uint32_t target,const uint32_t *args,unsigned count,uint32_t *status){
    CPUContext *c=xr_recomp_current();XrGuestThread *t=c->thread;
    if(xr_guest_current(GUEST_SLOT)!=t||c->termination||c->in_dpc||count>16||(count&&!args)||!xr_icall_has_target(c->calls,target))return false;
    uint32_t sp=t->frame.esp,bytes=(count+1)*4;
    if(sp<bytes||sp-bytes<t->stack||sp>t->stack+t->stack_size||!xr_ram_span(t->memory,sp-bytes,bytes))return false;
    jmp_buf exit_frame;c->termination=&exit_frame;c->memory_boundary=NULL;c->memory_fault=false;c->exit_status=0;c->entry_return_sp=sp;c->entry_return_slot=sp-bytes;
    bool ok=true;
    if(setjmp(exit_frame)==0){
        xr_guest_store(t->memory,sp-bytes,4,XR_ENTRY_RETURN_SENTINEL);
        for(unsigned i=0;i<count;i++)xr_guest_store(t->memory,sp-bytes+4+4*i,4,args[i]);
        t->frame.esp=sp-bytes;t->ebp=sp;
        if(!c->worker_child)xr_telemetry_note("guest_entry=dispatch target=%08" PRIx32 " attached=1 esp=%08" PRIx32 " ebp=%08" PRIx32 " stack_base=%08" PRIx32 " stack_top=%08" PRIx32 " tls=%08" PRIx32 " sentinel=%08" PRIx32,
            target,t->frame.esp,t->ebp,t->stack,t->stack+t->stack_size,t->tls,XR_ENTRY_RETURN_SENTINEL);
        uint64_t sentinel=0;
        ok=xr_recomp_try_icall(target)&&t->frame.esp==sp&&xr_guest_load(t->memory,sp-bytes,4,&sentinel)&&sentinel==XR_ENTRY_RETURN_SENTINEL;
    }
    c->termination=NULL;c->memory_boundary=NULL;c->entry_return_sp=c->entry_return_slot=0;t->frame.esp=sp;
    if(c->memory_fault){c->exit_status=0xc0000005u;ok=true;c->memory_fault=false;}
    if(status)*status=c->exit_status;
    return ok;
}
static int managed_worker(void *p){
    XrWorkerJob *j=p;CPUContext c={0};
    j->attached=xr_recomp_attach(&c,&j->guest,j->imports,j->calls);
    if(j->attached){c.workers=j->group;c.worker_child=true;}
    OSSignalEvent(&j->ready);OSWaitEvent(&j->go);
    uint32_t code=XR_NT_INVALID_PARAMETER;
    if(j->attached){
        if(__atomic_load_n(&j->run,__ATOMIC_ACQUIRE)&&!__atomic_load_n(&j->canceled,__ATOMIC_ACQUIRE)&&!xr_recomp_run_entry(j->routine,j->args,2,&code))code=XR_NT_INVALID_PARAMETER;
        if(!xr_recomp_detach(&c))abort();
    }
    xr_thread_guest_destroy(&j->guest);__atomic_store_n(&j->ended,true,__ATOMIC_RELEASE);
    return (int)code;
}
static bool output_word(XrMemory *m,uint32_t a){return a&&!(a&3)&&a<=XR_KERNEL_DATA_BASE-4&&xr_ram_span(m,a,4);}
uint32_t xr_recomp_system_thread_create(XrImports *r,const uint32_t *a){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    if(!c||c->imports!=r||c->in_dpc)return XR_NT_NOT_SUPPORTED;
    if(!output_word(r->memory,a[0])||(a[4]&&(!output_word(r->memory,a[4])||a[4]==a[0]))||!xr_icall_has_target(c->calls,a[9]))return XR_NT_INVALID_PARAMETER;
    if(a[1]||a[8]||a[7]>1)return XR_NT_NOT_SUPPORTED; /* extra KTHREAD, debug stack */
    XrGuestThread *parent=c->thread;
    if(a[3]>65536||(parent->tls_xbe&&a[3]&&((a[3]&3)||a[3]<parent->tls_bytes+parent->tls_zero+4)))return XR_NT_INVALID_PARAMETER;
    uint32_t stack=a[2]?a[2]:65536;if(stack<32768||stack>8*1024*1024)return XR_NT_INVALID_PARAMETER;
    const bool first_child=!c->workers;
    if(first_child){
        xr_boot_stage("child.group.begin");
        c->workers=xr_boot_calloc("worker_group",1,sizeof *c->workers);if(!c->workers)return XR_NT_NO_MEMORY;OSInitMutex(&c->workers->lock);
    }
    struct XrWorkerGroup *g=c->workers;OSLockMutex(&g->lock);
    if(g->closing){OSUnlockMutex(&g->lock);return XR_NT_NOT_SUPPORTED;}
    unsigned slot=XR_WORKERS;
    for(unsigned i=0;i<XR_WORKERS;i++){
        XrWorkerJob *j=g->jobs[i];
        if(j&&__atomic_load_n(&j->ended,__ATOMIC_ACQUIRE)){if(!xr_thread_join(&j->host,NULL))abort();free(j);g->jobs[i]=NULL;}
        if(!g->jobs[i]&&slot==XR_WORKERS)slot=i;
    }
    if(slot==XR_WORKERS){OSUnlockMutex(&g->lock);return XR_NT_NO_MEMORY;}
    XrWorkerJob *j=xr_boot_calloc("worker_job",1,sizeof *j);if(!j){OSUnlockMutex(&g->lock);return XR_NT_NO_MEMORY;}
    j->group=g;j->imports=r;j->calls=c->calls;j->routine=a[9];j->args[0]=a[5];j->args[1]=a[6];
    if(first_child)xr_boot_stage("child.stack_tls.begin");
    bool init=xr_thread_guest_init_child(&j->guest,parent,stack,a[3]);
    if(!init){free(j);OSUnlockMutex(&g->lock);return XR_NT_NO_MEMORY;}
    xr_telemetry_note("guest_tls=child kthread=%08x fs=%08x tls=%08x block_bytes=%u requested=%u",j->guest.kthread,j->guest.fs,j->guest.tls,j->guest.tls_block_bytes,a[3]);
    j->key=j->guest.kthread;OSInitEvent(&j->ready,false,OS_EVENT_MODE_MANUAL);OSInitEvent(&j->go,false,OS_EVENT_MODE_MANUAL);
    /* Guest-created workers must not consume the renderer's CPU1 either. */
    if(first_child)xr_boot_stage("child.host.begin");
    j->host=xr_thread_start_affinity(managed_worker,j,2*1024*1024,16,OS_THREAD_ATTRIB_AFFINITY_CPU2);
    if(!j->host){xr_thread_guest_destroy(&j->guest);free(j);OSUnlockMutex(&g->lock);return XR_NT_NO_MEMORY;}
    g->jobs[slot]=j;
    if(first_child)xr_boot_stage("child.wait_ready");
    OSWaitEvent(&j->ready);
    if(first_child)xr_boot_stage(j->attached?"child.attached":"child.attach_failed");
    XrHandle h=0;XrNtStatus st=j->attached?xr_nt_thread_open(r->nt,j->guest.kthread,&h):XR_NT_NO_MEMORY;
    if(!st&&a[7]){st=xr_nt_thread_hold_start(r->nt,j->key,&j->go,&j->canceled);if(st)xr_nt_close(r->nt,h);}
    if(!st){
        __atomic_store_n(&j->run,true,__ATOMIC_RELEASE);
        xr_guest_store(r->memory,a[0],4,h);if(a[4])xr_guest_store(r->memory,a[4],4,h);
    }
    if(st||!a[7])OSSignalEvent(&j->go);
    OSUnlockMutex(&g->lock);return st;
}
uint32_t xr_recomp_system_thread_terminate(XrImports *r,uint32_t status){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    if(!c||c->imports!=r||!c->termination||c->in_dpc)return XR_NT_NOT_SUPPORTED;
    c->exit_status=status;longjmp(*(jmp_buf *)c->termination,1);
}
/* cdecl EXCEPTION_DISPOSITION handlers. Only returning unwind handlers and
 * continue-execution without a nonlocal instruction/stack transfer are
 * supported by the generated-C ABI. Validate the entire chain before popping. */
typedef struct {uint32_t address,next,handler;} XrSehFrame;
static bool seh_word(XrMemory *m,uint32_t va,uint32_t *out){uint64_t v;if(!xr_ram_span(m,va,4)||!xr_guest_load(m,va,4,&v))return false;*out=(uint32_t)v;return true;}
uint32_t xr_recomp_seh(XrImports *r,const uint32_t *a,bool unwind){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    if(!c||c->imports!=r||c->in_dpc)return XR_NT_NOT_SUPPORTED;
    XrGuestThread *t=c->thread;uint32_t sp=t->frame.esp,head,target=unwind?a[0]:UINT32_MAX;
    if(unwind&&a[1])return XR_NT_NOT_SUPPORTED; /* cannot jump native C frames */
    if(!target)target=UINT32_MAX;
    if(!seh_word(r->memory,t->fs,&head)||sp<t->stack+816||sp>t->stack+t->stack_size)return XR_NT_INVALID_PARAMETER;
    XrSehFrame frames[64];unsigned n=0;uint32_t reg=head;
    while(reg!=target){
        if(reg==UINT32_MAX||n==64||(reg&3)||reg<sp||reg>t->stack+t->stack_size-8)return XR_NT_INVALID_PARAMETER;
        XrSehFrame *f=&frames[n++];f->address=reg;
        if(!seh_word(r->memory,reg,&f->next)||!seh_word(r->memory,reg+4,&f->handler)||
           !xr_icall_has_target(c->calls,f->handler)||(f->next!=UINT32_MAX&&f->next<=reg))return XR_NT_INVALID_PARAMETER;
        reg=f->next;
    }
    if(target!=UINT32_MAX&&((target&3)||target<sp||target>t->stack+t->stack_size-8))return XR_NT_INVALID_PARAMETER;
    uint32_t record=unwind?a[2]:a[0],scratch=sp-80,context=sp-796,callsp=sp-816,flags,code,parameters;
    if(!record&&unwind){record=scratch;memset(xr_ram_span(r->memory,record,80),0,80);xr_guest_store(r->memory,record,4,0xc0000027u);}
    else if(!record||!xr_ram_span(r->memory,record,80))return XR_NT_INVALID_PARAMETER;
    if(!seh_word(r->memory,record,&code)||!seh_word(r->memory,record+4,&flags)||!seh_word(r->memory,record+16,&parameters)||parameters>15)return XR_NT_INVALID_PARAMETER;
    if(record<sp&&record+80>callsp&&record!=scratch)return XR_NT_INVALID_PARAMETER;
    uint32_t ip=0;seh_word(r->memory,sp-4,&ip);
    memset(xr_ram_span(r->memory,context,716),0,716);
    xr_guest_store(r->memory,context,4,0x10003u);
    const uint32_t regs[]={t->edi,t->esi,t->ebx,t->frame.edx,t->ecx,t->frame.eax,t->ebp,ip,0,t->eflags,sp,0};
    for(unsigned i=0;i<12;i++)xr_guest_store(r->memory,context+156+4*i,4,regs[i]);
    if(unwind)xr_guest_store(r->memory,record+4,4,flags|2u|(target==UINT32_MAX?4u:0));
    for(unsigned i=0;i<n;i++){
        XrSehFrame *f=&frames[i];
        if(unwind)xr_fs_store(t,0,4,f->next);
        CPUContext saved=*c;XrGuestThread original=*t;c->in_dpc=true;
        uint32_t args[]={0,record,f->address,context,0};
        for(unsigned j=0;j<5;j++)xr_guest_store(r->memory,callsp+j*4,4,args[j]);
        t->frame.esp=callsp;
        bool ok=xr_recomp_try_icall(f->handler)&&t->frame.esp==callsp+4;uint32_t disposition=t->frame.eax;
        bool mem_failed=c->memory_fault;*t=original;restore_callback(c,&saved);c->memory_fault|=mem_failed;
        if(!ok)return XR_NT_INVALID_PARAMETER;
        if(disposition==1)continue;
        if(!unwind&&disposition==0&&!(flags&1)){
            uint32_t eip,esp,ebp;if(!seh_word(r->memory,context+184,&eip)||!seh_word(r->memory,context+196,&esp)||!seh_word(r->memory,context+180,&ebp)||eip!=ip||esp!=sp||ebp!=t->ebp)return XR_NT_NOT_SUPPORTED;
            /* Continue the original translated call only; general context
             * replacement and handler-selected native jumps are not modeled. */
            return XR_NT_OK;
        }
        return XR_NT_NOT_SUPPORTED;
    }
    if(unwind)return a[3];
    /* Unhandled exception is an actual guest failure, not successful return. */
    if(c->termination)return xr_recomp_system_thread_terminate(r,code);
    return code?code:XR_NT_INVALID_PARAMETER;
}
/* KFLOATING_SAVE has only 32 guest bytes; eight emulated doubles alone
 * require 64. A per-thread LIFO shadow retains the full modeled x87 state.
 * The guest record contains LE metadata, not a host pointer. */
uint32_t xr_recomp_fp_state(XrImports *r,uint32_t address,bool save){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    if(!c||c->imports!=r||c->in_dpc||!address||(address&3)||address>XR_KERNEL_DATA_BASE-32||
        !xr_ram_span(r->memory,address,32))return XR_NT_INVALID_PARAMETER;
    if(save){
        if(c->fp_depth==8||c->fp_serial==UINT32_MAX)return XR_NT_NO_MEMORY;
        for(unsigned i=0;i<c->fp_depth;i++)if(c->fp_saves[i].address==address)return XR_NT_INVALID_PARAMETER;
        XrFpSave *f=&c->fp_saves[c->fp_depth++];f->address=address;f->serial=++c->fp_serial;
        memcpy(f->stack,c->fp_stack,sizeof f->stack);f->top=c->fp_top;f->cmp=c->fp_cmp;f->control=c->fp_control_word;f->cc=c->fp_cc;
        memset(xr_ram_span(r->memory,address,32),0,32);
        xr_guest_store(r->memory,address,4,f->control);
        xr_guest_store(r->memory,address+4,4,(f->cc&0x4700u)|((f->top&7)<<11));
        xr_guest_store(r->memory,address+20,4,c->thread->kthread);
        xr_guest_store(r->memory,address+24,4,f->serial);
        xr_guest_store(r->memory,address+28,4,0x58524650u);
        memset(c->fp_stack,0,sizeof c->fp_stack);c->fp_top=0;c->fp_cmp=0;c->fp_cc=0;c->fp_control_word=0x37f;
        return XR_NT_OK;
    }
    if(!c->fp_depth)return XR_NT_INVALID_PARAMETER;
    XrFpSave *f=&c->fp_saves[c->fp_depth-1];uint64_t owner,serial,magic;
    if(f->address!=address||!xr_guest_load(r->memory,address+20,4,&owner)||owner!=c->thread->kthread||
        !xr_guest_load(r->memory,address+24,4,&serial)||serial!=f->serial||
        !xr_guest_load(r->memory,address+28,4,&magic)||magic!=0x58524650u)return XR_NT_INVALID_PARAMETER;
    memcpy(c->fp_stack,f->stack,sizeof f->stack);c->fp_top=f->top;c->fp_cmp=f->cmp;c->fp_control_word=f->control;c->fp_cc=f->cc;
    memset(f,0,sizeof *f);c->fp_depth--;memset(xr_ram_span(r->memory,address,32),0,32);return XR_NT_OK;
}
uint32_t xr_recomp_shutdown_register(XrImports *r,uint32_t address,uint32_t enable){
    CPUContext *c=OSGetThreadSpecific(SLOT);uint64_t routine=0,priority=0;
    if(!c||c->imports!=r||!address||!xr_ram_span(r->memory,address,16))return XR_NT_INVALID_PARAMETER;
    address&=XR_RAM_BYTES-1;
    enable&=255u; /* BOOLEAN is the low byte of the stack argument. */
    if(enable&&(!xr_guest_load(r->memory,address,4,&routine)||!xr_guest_load(r->memory,address+4,4,&priority)||
        !xr_icall_has_target(c->calls,(uint32_t)routine)))return XR_NT_INVALID_PARAMETER;
    return xr_nt_shutdown_register(r->nt,r->memory,address,(uint32_t)routine,(int32_t)priority,enable!=0);
}
bool xr_recomp_shutdown_notifications(void){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    if(!c||c->in_dpc||c->worker_child)return false;
    XrShutdownCall list[32];unsigned n=xr_nt_shutdown_take(c->imports->nt,list);
    XrGuestThread *t=c->thread;
    for(unsigned i=0;i<n;i++){
        uint32_t sp=t->frame.esp;
        if(sp<8||sp-8<t->stack||sp>t->stack+t->stack_size||!xr_icall_has_target(c->calls,list[i].routine))return false;
        CPUContext saved=*c;XrGuestThread original=*t;c->in_dpc=true;
        xr_guest_store(t->memory,sp-8,4,0);xr_guest_store(t->memory,sp-4,4,list[i].address);t->frame.esp=sp-8;
        bool ok=xr_recomp_try_icall(list[i].routine)&&t->frame.esp==sp;
        bool mem_failed=c->memory_fault;*t=original;restore_callback(c,&saved);c->memory_fault|=mem_failed;if(!ok)return false;
    }
    return true;
}
uint32_t xr_recomp_firmware_return(XrImports *r,uint32_t routine){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    if(!c||c->imports!=r||!c->termination||c->in_dpc||routine>4||(routine&&c->worker_child)){
        xr_telemetry_note("firmware_return=unsupported routine=%u attached=%u boundary=%u child=%u in_dpc=%u",routine,(unsigned)(c&&c->imports==r),(unsigned)(c&&c->termination),(unsigned)(c&&c->worker_child),(unsigned)(c&&c->in_dpc));
        return XR_NT_NOT_SUPPORTED;
    }
    /* All standard root firmware transitions terminate the virtual guest.
       Never reboot the host or silently continue after a reboot request. */
    xr_telemetry_note("firmware_return=virtual_exit routine=%u",routine);
    if(!c->worker_child&&!xr_recomp_shutdown_notifications())return XR_NT_INVALID_PARAMETER;
    if(routine==2&&!xr_pages_request_reboot(r->pages))return XR_NT_INVALID_PARAMETER;
    xr_nt_request_shutdown(r->nt);return xr_recomp_system_thread_terminate(r,routine==4?XR_NT_IO_ERROR:0);
}
bool xr_recomp_io_callback(XrImports *r,uint32_t routine,const uint32_t *args,unsigned count,uint32_t *result){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    if(!c||c->imports!=r||!result||count>3||!xr_icall_has_target(c->calls,routine))return false;
    XrGuestThread *t=c->thread;uint32_t sp=t->frame.esp,bytes=(count+1)*4;
    if(sp<bytes||sp-bytes<t->stack||sp>t->stack+t->stack_size)return false;
    CPUContext saved=*c;XrGuestThread original=*t;c->in_dpc=true;
    xr_guest_store(t->memory,sp-bytes,4,0);
    for(unsigned i=0;i<count;i++)xr_guest_store(t->memory,sp-bytes+4+4*i,4,args[i]);
    t->frame.esp=sp-bytes;
    bool ok=xr_recomp_try_icall(routine)&&t->frame.esp==sp;*result=t->frame.eax;
    bool mem_failed=c->memory_fault;*t=original;restore_callback(c,&saved);c->memory_fault|=mem_failed;return ok;
}
/* IRQL is guest thread state, not a request to mask physical Wii U interrupts. */
uint32_t xr_recomp_irql(XrImports *r,uint32_t level,bool raise){
    CPUContext *c=OSGetThreadSpecific(SLOT);uint64_t old;
    if(!c||c->imports!=r||level>31||!xr_fs_load(c->thread,0x24,1,&old)||old>31||
       (raise?level<old:level>old))return XR_NT_INVALID_PARAMETER;
    xr_fs_store(c->thread,0x24,1,level);return raise?(uint32_t)old:XR_NT_OK;
}
uint32_t xr_recomp_sync_interrupt(XrImports *r,const uint32_t *a){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    if(!c||c->imports!=r||!xr_icall_has_target(c->calls,a[1]))return 0;
    XrGuestThread *t=c->thread;uint32_t sp=t->frame.esp,level;
    uint64_t old;
    if(sp<8||sp-8<t->stack||sp>t->stack+t->stack_size||!xr_ram_span(t->memory,sp-8,8)||
       !xr_fs_load(t,0x24,1,&old)||!xr_nt_interrupt_enter(r->nt,r->memory,a[0],&level))return 0;
    if(old>level){xr_nt_interrupt_leave(r->nt);return 0;}
    CPUContext saved=*c;XrGuestThread original=*t;
    c->in_dpc=true;xr_fs_store(t,0x24,1,level);
    xr_guest_store(t->memory,sp-8,4,0);xr_guest_store(t->memory,sp-4,4,a[2]);t->frame.esp=sp-8;
    bool ok=xr_recomp_try_icall(a[1])&&t->frame.esp==sp;uint32_t result=t->frame.eax&255u;
    bool mem_failed=c->memory_fault;*t=original;restore_callback(c,&saved);c->memory_fault|=mem_failed;xr_fs_store(t,0x24,1,old);xr_nt_interrupt_leave(r->nt);
    return ok&&result!=0;
}
uint32_t xr_recomp_bugcheck(XrImports *r,uint32_t code){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    if(!c||c->imports!=r||!c->termination||c->in_dpc)return XR_NT_NOT_SUPPORTED;
    fprintf(stderr,"guest bugcheck: %08" PRIx32 "\n",code);
    xr_nt_request_shutdown(r->nt);return xr_recomp_system_thread_terminate(r,code);
}
/* Bounded cdecl decoder: never pass a guest format string to host printf.
 * Deliberately supports only plain scalar conversions, with no %n or floats. */
static bool debug_char(XrMemory *m,uint32_t a,char *out){
    uint64_t v;if(!a||!xr_ram_span(m,a,1)||!xr_guest_load(m,a,1,&v))return false;*out=(char)v;return true;
}
uint32_t xr_recomp_dbgprint(XrImports *r,uint32_t stack){
    uint64_t fmt;char line[512];size_t used=0;unsigned arg=0;
    if(!stack||!xr_ram_span(r->memory,stack,4)||!xr_guest_load(r->memory,stack,4,&fmt)||!fmt)return XR_NT_INVALID_PARAMETER;
    for(unsigned i=0;i<256;i++){
        char ch;if(!debug_char(r->memory,(uint32_t)fmt+i,&ch))return XR_NT_INVALID_PARAMETER;
        if(!ch){line[used]=0;fprintf(stderr,"%s",line);return XR_NT_OK;}
        if(ch!='%'){if(used+1>=sizeof line)return XR_NT_BUFFER_TOO_SMALL;line[used++]=ch;continue;}
        if(++i>=256||!debug_char(r->memory,(uint32_t)fmt+i,&ch))return XR_NT_INVALID_PARAMETER;
        if(ch=='%'){if(used+1>=sizeof line)return XR_NT_BUFFER_TOO_SMALL;line[used++]='%';continue;}
        uint64_t raw;if(++arg>16||!xr_ram_span(r->memory,stack+arg*4,4)||!xr_guest_load(r->memory,stack+arg*4,4,&raw))return XR_NT_INVALID_PARAMETER;
        uint32_t val=(uint32_t)raw;char tmp[32];int n=0;
        if(ch=='s'){
            for(unsigned j=0;j<128;j++){char c;if(!debug_char(r->memory,val+j,&c))return XR_NT_INVALID_PARAMETER;if(!c)break;
                if(j==127||used+1>=sizeof line)return XR_NT_BUFFER_TOO_SMALL;
                line[used++]=c;}
            continue;
        }
        switch(ch){case 'd':case 'i':n=snprintf(tmp,sizeof tmp,"%d",(int32_t)val);break;
            case 'u':n=snprintf(tmp,sizeof tmp,"%u",val);break;
            case 'x':n=snprintf(tmp,sizeof tmp,"%x",val);break;case 'X':n=snprintf(tmp,sizeof tmp,"%X",val);break;
            case 'p':n=snprintf(tmp,sizeof tmp,"0x%08x",val);break;
            case 'c':tmp[0]=(char)val;n=1;break;default:return XR_NT_NOT_SUPPORTED;}
        if(n<0||(size_t)n>=sizeof tmp||used+(size_t)n>=sizeof line)return XR_NT_BUFFER_TOO_SMALL;
        memcpy(line+used,tmp,(size_t)n);used+=(size_t)n;
    }
    return XR_NT_BUFFER_TOO_SMALL;
}
bool xr_recomp_try_icall(uint32_t a){return try_call(xr_recomp_current(),a,false);}
void xr_recomp_icall_ctx(CPUContext *c,uint32_t a){
    if(try_call(c,a,true))return;
    if(c->memory_fault&&c->memory_boundary)longjmp(*(jmp_buf *)c->memory_boundary,1);
    abort();
}
void xr_recomp_icall(uint32_t a){xr_recomp_icall_ctx(xr_recomp_current(),a);}

/* Real, stable function pointers, one wrapper for each supported ordinal.
 * No mutable pending-target slot that could be overwritten by another lookup. */
#define XR_IMPORT(o,n,name) static void thunk_##o(void){xr_recomp_icall(0xfe000000u+4u*(o));}
#include "xr_import_ordinals.inc"
#undef XR_IMPORT
recomp_func_t recomp_lookup_kernel(uint32_t a){
    if(a<0xfe000000u||a>=0xfe004000u||(a&3))return NULL;
    switch((a-0xfe000000u)/4){
#define XR_IMPORT(o,n,name) case o:return thunk_##o;
#include "xr_import_ordinals.inc"
#undef XR_IMPORT
    default:return NULL;}
}
recomp_func_t recomp_lookup_manual(uint32_t a){
    CPUContext *c=OSGetThreadSpecific(SLOT);return c?xr_icall_lookup_manual(c->calls,a):NULL;
}

/* Timebase scaled in whole seconds and remainder to avoid overflow.
 * Shared first-call origin, independent of scheduling or wall-clock changes. */
static uint64_t tsc_origin;
static bool tsc_started;
uint64_t xbox_ReadTimeStampCounter(void){
    trace_lock();uint64_t now=(uint64_t)OSGetSystemTime();
    if(!tsc_started){tsc_origin=now;tsc_started=true;}
    uint64_t ticks=now-tsc_origin;trace_unlock();uint64_t hz=OSTimerClockSpeed;
    return (ticks/hz)*UINT64_C(733333333)+(ticks%hz)*UINT64_C(733333333)/hz;
}
volatile int g_xbox_spin_sleep=1,g_xbox_irq_pending=0;
void xbox_SpinWait(uint32_t va){
    xr_telemetry_spin_wait(va);
    /* No claim that a pending device interrupt has been delivered. */
    if(__atomic_load_n(&g_xbox_spin_sleep,__ATOMIC_RELAXED))xr_sleep_ns(1000000);
    else if(__atomic_load_n(&g_xbox_irq_pending,__ATOMIC_RELAXED))OSYieldThread();
}
void xbox_Cpuid(uint32_t leaf,uint32_t subleaf,uint32_t out[4]){
    (void)subleaf;if(!out)return;
    memset(out,0,4*sizeof *out);if(leaf>2)leaf=2;
    if(leaf==0){out[0]=2;out[1]=0x756e6547u;out[2]=0x6c65746eu;out[3]=0x49656e69u;}
    else if(leaf==1){out[0]=0x683u;/* conservative upstream default: MMX/FXSR/SSE not advertised */out[3]=0x0003f9ffu;}
    else{out[0]=0x03020101u;out[3]=0x0c040841u;}
}
static void diagnostic(const char *format,...){
    CPUContext *c=OSGetThreadSpecific(SLOT);char local[256];char *buffer=c?c->diagnostic:local;
    va_list ap;va_start(ap,format);vsnprintf(buffer,sizeof local,format,ap);va_end(ap);
    if(c)c->diagnostic_count++;
    fprintf(stderr,"%s\n",buffer);
}
unsigned xr_recomp_last_diagnostic(char *out,size_t size){
    CPUContext *c=OSGetThreadSpecific(SLOT);if(out&&size)snprintf(out,size,"%s",c?c->diagnostic:"");return c?c->diagnostic_count:0;
}
uint32_t xbox_PortIn(uint32_t port,int n){
    CPUContext *c=xr_recomp_current();uint32_t v;
    if(n!=1&&n!=2&&n!=4){diagnostic("invalid port width: %d",n);return UINT32_MAX;}
    if(xr_port_read(c->thread->memory,(uint16_t)port,(unsigned)n,&v))return v;
    diagnostic("unmapped port IN: %04" PRIx32 " width=%d",port&0xffffu,n);
    return UINT32_MAX>>(32-8*n); /* unmapped bus, not a successful device read */
}
void xbox_PortOut(uint32_t port,uint32_t v,int n){
    CPUContext *c=xr_recomp_current();
    if(n>0&&xr_port_write(c->thread->memory,(uint16_t)port,(unsigned)n,v))return;
    diagnostic("unmapped/invalid port OUT: %04" PRIx32 " width=%d",port&0xffffu,n);
}
void recomp_debug_service(uint32_t service,uint32_t a){
    CPUContext *c=xr_recomp_current();XrMemory *m=c->thread->memory;uint64_t n,max,ptr;
    if(service!=1){diagnostic("unsupported DebugService %" PRIu32,service);return;}
    if(!a||!xr_ram_span(m,a,8)||!xr_guest_load(m,a,2,&n)||!xr_guest_load(m,a+2,2,&max)||!xr_guest_load(m,a+4,4,&ptr)||n>max||
       (n&&(!ptr||!xr_ram_span(m,(uint32_t)ptr,(size_t)n)))){diagnostic("invalid DebugService ANSI_STRING: %08" PRIx32,a);return;}
    char message[200];size_t count=n<sizeof message-1?(size_t)n:sizeof message-1;
    if(count&&!xr_memory_ram_read(m,(uint32_t)ptr,message,count)){diagnostic("invalid DebugService data");return;}
    message[count]=0;diagnostic("[GUEST] %s",message);
}
void recomp_unimpl(const char *text,uint32_t va){xr_telemetry_unimpl(va,text);diagnostic("untranslated instruction at %08" PRIx32 ": %.160s",va,text?text:"(unknown)");}
