#include "recomp_types.h"
#include "xr_nt_guest.h"
#include <inttypes.h>
#include <coreinit/time.h>
#include <stdarg.h>
#include <setjmp.h>
#include <coreinit/event.h>
#include <coreinit/mutex.h>

ptrdiff_t g_xbox_mem_offset;
uint32_t g_xbox_code_lo,g_xbox_code_hi;
volatile uint32_t g_icall_trace[ICALL_TRACE_SIZE];
volatile uint32_t g_icall_trace_idx;
volatile uint64_t g_icall_count;
static XrMemory *image_owner;
static uint32_t trace_gate;
/* A bounded number of unique diagnostic addresses per image avoids flooding
 * the console. These helpers never change the guest stack or registers. */
static uint32_t logged[2][32];
static unsigned logged_count[2];
static void trace_lock(void){
    for(;;){uint32_t expected=0;if(__atomic_compare_exchange_n(&trace_gate,&expected,1,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED))return;xr_sleep_ns(1000);}
}
static void trace_unlock(void){__atomic_store_n(&trace_gate,0,__ATOMIC_RELEASE);}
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
static void trace_record(uint32_t va){
    trace_lock();uint32_t i=g_icall_trace_idx;
    g_icall_trace[i&(ICALL_TRACE_SIZE-1)]=va;g_icall_trace_idx=i+1;
    g_icall_count=g_icall_count+1;trace_unlock();
}
void xr_recomp_trace_snapshot(XrIcallTrace *out){
    if(!out)return;
    trace_lock();out->count=g_icall_count;out->index=g_icall_trace_idx;
    for(unsigned i=0;i<ICALL_TRACE_SIZE;i++)out->targets[i]=g_icall_trace[i];
    trace_unlock();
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
    if(!r->nt||xr_nt_thread_register(r->nt,t->kthread)!=XR_NT_OK)return false;
    memset(c,0,sizeof *c);c->thread=t;c->imports=r;c->calls=calls;c->fp_control_word=0x37f;
    OSSetThreadSpecific(SLOT,c);return true;
}
bool xr_recomp_detach(CPUContext *c){if(!c||OSGetThreadSpecific(SLOT)!=c)return false;if(xr_nt_thread_unregister(c->imports->nt,c->thread->kthread)!=XR_NT_OK)return false;OSSetThreadSpecific(SLOT,NULL);if(!c->worker_child)join_workers(c->workers);c->workers=NULL;return true;}
CPUContext *xr_recomp_current(void){CPUContext *c=OSGetThreadSpecific(SLOT);if(!c)abort();return c;}
uint32_t *xr_recomp_reg(unsigned reg){
    XrGuestThread *t=xr_recomp_current()->thread;
    switch(reg){case XR_REG_EAX:return &t->frame.eax;case XR_REG_ECX:return &t->ecx;case XR_REG_EDX:return &t->frame.edx;
    case XR_REG_ESP:return &t->frame.esp;case XR_REG_EBX:return &t->ebx;case XR_REG_ESI:return &t->esi;
    case XR_REG_EDI:return &t->edi;case XR_REG_EBP:return &t->ebp;case XR_REG_FS:return &t->fs;case XR_REG_EFLAGS:return &t->eflags;default:abort();}
}
void *xr_recomp_ram(uint32_t a,size_t n){void *p=xr_ram_span(xr_recomp_current()->thread->memory,a,n);if(!p)abort();return p;}
void *xr_recomp_host_span(uintptr_t p,size_t n){
    uintptr_t base=(uintptr_t)xr_recomp_current()->thread->memory->ram;
    if(!base||p<base||p-base>=XR_RAM_BYTES||n>XR_RAM_BYTES-(p-base))abort();
    return (void *)p;
}
/* Serialize explicit LOCK helpers including cross-word/64-bit cases.
 * Aligned, single-word operations additionally use hardware CAS, so they
 * are indivisible against native aligned word stores. Cross-word operations
 * are atomic relative to other helpers only, not unsynchronized MEM stores. */
static uint32_t atomic_gate;
static uint64_t replacement(unsigned op,uint64_t old,uint64_t c,uint64_t v,uint64_t mask){
    switch(op){case XR_AT_ADD:return (old+v)&mask;case XR_AT_OR:return (old|v)&mask;case XR_AT_AND:return old&v;
    case XR_AT_XOR:return (old^v)&mask;case XR_AT_XCHG:return v;case XR_AT_CAS:return old==c?v:old;default:abort();}
}
uint64_t xr_recomp_atomic(uintptr_t p,unsigned n,unsigned op,uint64_t c,uint64_t v){
    if(n!=1&&n!=2&&n!=4&&n!=8)abort();
    uint8_t *bytes=xr_recomp_host_span(p,n);
    uint64_t mask=n==8?UINT64_MAX:((UINT64_C(1)<<(8*n))-1);c&=mask;v&=mask;
    for(;;){uint32_t expected=0;if(__atomic_compare_exchange_n(&atomic_gate,&expected,1,false,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED))break;xr_sleep_ns(1000);}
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
    __atomic_store_n(&atomic_gate,0,__ATOMIC_RELEASE);return old;
}
uint32_t xbox_MmioLoad(uint32_t a,int n){uint64_t v;if(n<=0||n>4||!xr_guest_load(xr_recomp_current()->thread->memory,a,(unsigned)n,&v))abort();return (uint32_t)v;}
void xbox_MmioStore(uint32_t a,uint32_t v,int n){if(n<=0||n>4||!xr_guest_store(xr_recomp_current()->thread->memory,a,(unsigned)n,v))abort();}
bool xr_recomp_try_icall(uint32_t a){
    CPUContext *c=xr_recomp_current();XrGuestThread *t=c->thread;uint32_t sp=t->frame.esp;
    trace_record(a);
    /* Generated caller pushes guest return VA. Kernel dispatch expects arg0;
       native translated callbacks receive the original stack and own their RET. */
    if(!xr_ram_span(t->memory,sp,4)||sp>UINT32_MAX-4)return false;
    bool kernel=a>=0xfe000000u&&a<0xfe004000u&&!(a&3);
    if(image_owner==t->memory&&!kernel&&(a<g_xbox_code_lo||a>=g_xbox_code_hi)){
        recomp_icall_not_code_log(a);return false;
    }
    if(kernel)t->frame.esp+=4;
    if(xr_icall(c->calls,c->imports,t,a)){
        unsigned ordinal=(a-0xfe000000u)/4;
        if(kernel&&(ordinal==161||ordinal==238||ordinal==99||ordinal==158||ordinal==159||ordinal==233||ordinal==234||ordinal==235))return xr_recomp_pump_dpcs();
        return true;
    }
    if(kernel)t->frame.esp=sp;
    recomp_icall_fail_log(a);
    return false;
}
bool xr_recomp_pump_dpcs(void){
    CPUContext *c=xr_recomp_current();XrGuestThread *t=c->thread;
    uint64_t irql=0;if(!xr_fs_load(c->thread,0x24,1,&irql))return false;if(irql>=2||c->in_dpc)return true;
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
        *t=original;*c=saved;xr_fs_store(t,0x24,1,irql);xr_nt_dpc_finish(nt,call.address);
        if(!ok)break;
    }
    xr_nt_dpc_end(nt);return ok;
}
/* An explicit entry boundary owns the non-returning system-thread exit.
 * No OSExitThread is performed until C-side ownership has been unwound. */
bool xr_recomp_run_entry(uint32_t target,const uint32_t *args,unsigned count,uint32_t *status){
    CPUContext *c=xr_recomp_current();XrGuestThread *t=c->thread;
    if(c->termination||c->in_dpc||count>16||(count&&!args)||!xr_icall_has_target(c->calls,target))return false;
    uint32_t sp=t->frame.esp,bytes=(count+1)*4;
    if(sp<bytes||sp-bytes<t->stack||sp>t->stack+t->stack_size||!xr_ram_span(t->memory,sp-bytes,bytes))return false;
    jmp_buf exit_frame;c->termination=&exit_frame;c->exit_status=0;
    bool ok=true;
    if(setjmp(exit_frame)==0){
        xr_guest_store(t->memory,sp-bytes,4,0);
        for(unsigned i=0;i<count;i++)xr_guest_store(t->memory,sp-bytes+4+4*i,4,args[i]);
        t->frame.esp=sp-bytes;
        ok=xr_recomp_try_icall(target)&&t->frame.esp==sp;
    }
    c->termination=NULL;t->frame.esp=sp;if(status)*status=c->exit_status;return ok;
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
    uint32_t tls=parent->tls_bytes+parent->tls_zero;
    if(a[3]>65536)return XR_NT_INVALID_PARAMETER;
    uint32_t zeros=parent->tls_zero+(a[3]>tls?a[3]-tls:0);
    uint32_t stack=a[2]?a[2]:65536;if(stack<32768||stack>8*1024*1024)return XR_NT_INVALID_PARAMETER;
    if(!c->workers){
        c->workers=calloc(1,sizeof *c->workers);if(!c->workers)return XR_NT_NO_MEMORY;OSInitMutex(&c->workers->lock);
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
    XrWorkerJob *j=calloc(1,sizeof *j);if(!j){OSUnlockMutex(&g->lock);return XR_NT_NO_MEMORY;}
    j->group=g;j->imports=r;j->calls=c->calls;j->routine=a[9];j->args[0]=a[5];j->args[1]=a[6];
    bool init=parent->tls_xbe?xr_thread_guest_init_xbe(&j->guest,r->memory,r->pages,stack,parent->tls_source,parent->tls_bytes,zeros):
                            xr_thread_guest_init(&j->guest,r->memory,r->pages,stack,parent->tls_source,parent->tls_bytes,zeros);
    if(!init){free(j);OSUnlockMutex(&g->lock);return XR_NT_NO_MEMORY;}
    j->key=j->guest.kthread;OSInitEvent(&j->ready,false,OS_EVENT_MODE_MANUAL);OSInitEvent(&j->go,false,OS_EVENT_MODE_MANUAL);
    j->host=xr_thread_start(managed_worker,j,256*1024,16);
    if(!j->host){xr_thread_guest_destroy(&j->guest);free(j);OSUnlockMutex(&g->lock);return XR_NT_NO_MEMORY;}
    g->jobs[slot]=j;OSWaitEvent(&j->ready);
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
uint32_t xr_recomp_firmware_return(XrImports *r,uint32_t routine){
    CPUContext *c=OSGetThreadSpecific(SLOT);
    if(!c||c->imports!=r||!c->termination||c->in_dpc||routine!=0)return XR_NT_NOT_SUPPORTED;
    xr_nt_request_shutdown(r->nt);return xr_recomp_system_thread_terminate(r,0);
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
    *t=original;*c=saved;xr_fs_store(t,0x24,1,old);xr_nt_interrupt_leave(r->nt);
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
void xr_recomp_icall(uint32_t a){if(!xr_recomp_try_icall(a))abort();}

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
    (void)va;
    /* No claim that a pending device interrupt has been delivered. */
    if(__atomic_load_n(&g_xbox_spin_sleep,__ATOMIC_RELAXED))xr_sleep_ns(1000000);
    else OSYieldThread();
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
    if(count&&!xr_memory_read(m,(uint32_t)ptr,message,count)){diagnostic("invalid DebugService data");return;}
    message[count]=0;diagnostic("[GUEST] %s",message);
}
void recomp_unimpl(const char *text,uint32_t va){diagnostic("untranslated instruction at %08" PRIx32 ": %.160s",va,text?text:"(unknown)");}
