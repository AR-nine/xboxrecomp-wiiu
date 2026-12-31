#include "recomp_types.h"
#include <stdatomic.h>
#include "xr_worker_lifecycle.h"
#include "xr_nt_guest.h"
#include "xr_nv2a_port.h"
#include "xr_apu_mmio.h"
#include "xr_io.h"
#include "xr_telemetry.h"
#include "xr_pb_exec.h"
#include "xr_kernel_data.h"
#include <coreinit/time.h>
#include <coreinit/core.h>
#include <whb/proc.h>
#include <whb/sdcard.h>

static FILE *report;static unsigned checks,failed;
#define CHECK(x) do{checks++;if(!(x)){failed++;if(report)fprintf(report,"FAIL %d: %s\n",__LINE__,#x);}}while(0)
static void set_regs(uint32_t v){
    g_eax=v;g_ecx=v+1;g_edx=v+2;g_ebx=v+3;g_ebp=v+4;g_esi=v+5;g_edi=v+6;
    g_eflags=(v+7)|0x200u;g_seh_ebp=v+8;g_df=1;g_fp_top=3;g_fp_control_word=0x37f;g_fp_cmp=2;g_fp_cc=0x4500;g_mxcsr=0x1f80|(v&0x6000);
    for(unsigned i=0;i<8;i++)g_fp_stack[i]=v+i;
#define SET(n) g_xmm##n.u[0]=v+n;g_mm##n.q=v+n
    SET(0);SET(1);SET(2);SET(3);SET(4);SET(5);SET(6);SET(7);
#undef SET
}
static bool regs_equal(uint32_t v){
    bool ok=g_eax==v&&g_ecx==v+1&&g_edx==v+2&&g_ebx==v+3&&g_ebp==v+4&&g_esi==v+5&&g_edi==v+6&&g_eflags==((v+7)|0x200u)&&g_seh_ebp==v+8&&g_df==1&&g_fp_top==3&&g_fp_control_word==0x37f&&g_fp_cmp==2&&g_fp_cc==0x4500&&g_mxcsr==(0x1f80|(v&0x6000));
    for(unsigned i=0;i<8;i++)ok=ok&&g_fp_stack[i]==v+i;
#define EQ(n) ok=ok&&g_xmm##n.u[0]==v+n&&g_mm##n.q==v+n
    EQ(0);EQ(1);EQ(2);EQ(3);EQ(4);EQ(5);EQ(6);EQ(7);
#undef EQ
    return ok;
}
typedef struct {XrGuestThread *thread;XrImports *imports;} Job;
static int worker(void *p){Job *j=p;CPUContext ctx={0};if(!xr_recomp_attach(&ctx,j->thread,j->imports,NULL))return 1;
    if(g_mxcsr!=0x1f80)return 3;
    uint32_t sp=g_esp;set_regs(500);g_mxcsr=0x3f80;CHECK(g_mxcsr==0x3f80);g_mxcsr=0x1f80;PUSH32(g_esp,0xabcdef01);xbox_SpinWait(0);bool ok=regs_equal(500)&&g_fs_base==j->thread->fs&&g_esp==sp-4&&MEM32(g_esp)==0xabcdef01;
    g_esp=sp;return xr_recomp_detach(&ctx)&&ok?0:2;}
static void manual_a(void){g_eax=MEM32(g_esp+4)+1;g_esp+=8;}
static unsigned dpc_calls;static uint32_t dpc_args[4];
static void manual_dpc(void){for(unsigned i=0;i<4;i++)dpc_args[i]=MEM32(g_esp+4+i*4);dpc_calls++;g_eax=0xdeadbeef;g_esp+=20;}
static void system_worker(void){
    uint32_t dst=MEM32(g_esp+4),value=MEM32(g_esp+8);
    MEM32(dst)=value;MEM32(dst+4)=g_fs_base;MEM32(dst+8)=MEM32(g_fs_base+0x28);
    MEM32(dst+12)=MEM32(g_fs_base+8);
    if(value==0xcafe){
        XrNt *nt=xr_recomp_current()->imports->nt;
        MEM32(dst+20)=xr_nt_delay(nt,0,0,true);
    }else if(value==0xa1e7){
        XrNt *nt=xr_recomp_current()->imports->nt;MEM32(dst+20)=xr_nt_delay(nt,-10000000,1,true);
    }else if(value==0xd123){
        xr_sleep_ns(30000000);
        MEM32(dst+20)=xr_nt_shutdown_register(xr_recomp_current()->imports->nt,xr_recomp_current()->thread->memory,0x7d30,0x11024,2,true);
    }else if(value==0xd456){
        xr_sleep_ns(30000000);
        uint32_t a[]={dst+24,0,65536,xr_recomp_current()->thread->tls_block_bytes,0,dst+64,0xabcd,0,0,0x11010};
        for(unsigned i=10;i;i--)PUSH32(g_esp,a[i-1]);
        PUSH32(g_esp,0);xr_recomp_icall(0xfe000000u+255*4);MEM32(dst+20)=g_eax;
        if(!g_eax)xr_nt_close(xr_recomp_current()->imports->nt,MEM32(dst+24));
    }else if(value==0xc119){
        XrNt *nt=xr_recomp_current()->imports->nt;
        uint32_t first=xr_nt_critical_enter(nt,0x7d80);
        MEM32(dst+20)=first|xr_nt_critical_enter(nt,0x7d80);
    }else if(value==0xbeef){
        XrNt *nt=xr_recomp_current()->imports->nt;int64_t poll=0;
        MEM32(dst+20)=xr_nt_wait(nt,MEM32(dst+24),&poll);
    }
    if(value==0x12345678){
        /* Real child XAPI access, including negative TLS index and private data. */
        uint32_t slot=MEM32(g_fs_base+4)+MEM32(0x750c)*4;
        uint32_t data=MEM_READ32(slot);
        MEM32(dst+36)=slot;MEM32(dst+40)=data;
        MEM32(dst+44)=MEM_READ32(data);MEM32(dst+48)=MEM_READ32(data+8);
        MEM_WRITE32(data+8,5);MEM32(dst+52)=MEM_READ32(data+8);

        XrGuestThread *t=xr_recomp_current()->thread;
        bool guarded=xr_pages_protection(t->pages,t->stack-4096)==1&&xr_pages_protection(t->pages,t->stack+t->stack_size)==1;
        MEM32(dst+32)=guarded;
        uint32_t top=t->stack+t->stack_size,logical=MEM_READ32(g_fs_base+4);
        bool room=top-logical==XR_GUEST_STACK_HEADROOM&&top-g_esp>=XR_GUEST_STACK_HEADROOM&&
            xr_pages_protection(t->pages,logical)==4&&xr_memory_access(t->memory,logical,XR_GUEST_STACK_HEADROOM,XR_ACCESS_READ|XR_ACCESS_WRITE);
        if(room){MEM_WRITE32(logical,0xa1b2c3d4);MEM_WRITE32(top-4,0x12345678);room=MEM_READ32(logical)==0xa1b2c3d4&&MEM_READ32(top-4)==0x12345678;}
        MEM32(dst+56)=room;
        MEM32(dst+24)=OSGetCoreId();MEM32(dst+28)=OSGetThreadAffinity(OSGetCurrentThread());
        PUSH32(g_esp,0x10203040);PUSH32(g_esp,0);
        xr_recomp_icall(0xfe000000u+258*4);
        MEM32(dst+16)=1; /* must never execute */
    }
    g_esp+=12;
}
static unsigned apu_isr_calls,usb_isr_calls;static uint32_t apu_idle_handle,apu_isr_irql;
static void apu_test_isr(void){
    apu_isr_calls++;apu_isr_irql=MEM_READ8(g_fs_base+0x24);
    apu_idle_handle=MEM_READ32(0xfe801304);
    MEM_WRITE32(0xfe801000,0x71);MEM_WRITE32(0xfe801100,0);
    g_eax=1;g_esp+=12;
}
static void usb_test_isr(void){usb_isr_calls++;g_eax=1;g_esp+=12;}
static void gpu_isr(void){
    MEM_WRITE32(0x7690,MEM_READ32(g_esp+4));MEM_WRITE32(0x7694,MEM_READ32(g_esp+8));
    MEM_WRITE32(0x7698,MEM_READ8(g_fs_base+0x24));
    MEM_WRITE32(0xfd400100,0x10000);MEM_WRITE32(0x76a4,1);g_eax=1;g_esp+=12;
}
/* Deliberately overlap a real ordinal 153 call with an APU IRQ pump.
 * Deadlines turn an accidentally blocking pump into a failed check. */
enum { IRQ_ROUNDS=32, IRQ_WORD=0x76f0 };
static atomic_uint irq_entered,irq_release,irq_done,irq_ack;
static bool irq_wait(atomic_uint *counter,unsigned value){
    uint64_t start=xr_monotonic_ns();
    while(atomic_load(counter)<value){
        if(xr_monotonic_ns()-start>1000000000ull)return false;
        xr_sleep_ns(100000);
    }
    return true;
}
static void interrupt_sync(void){
    uint32_t arg=MEM32(g_esp+4);
    if(arg==IRQ_WORD){
        unsigned round=atomic_fetch_add(&irq_entered,1)+1;
        bool ok=MEM8(g_fs_base+0x24)==5 && irq_wait(&irq_release,round);
        uint32_t expected=MEM_READ32(arg);
        uint32_t old=RECOMP_ATOMIC_CAS32(XBOX_PTR(arg),expected,0);
        g_eax=ok && expected==round && old==round && MEM_READ32(arg)==0;
    }else{
        MEM32(0x7680)=MEM8(g_fs_base+0x24);MEM32(0x7684)=arg;g_eax=1;
    }
    g_esp+=8;
}
typedef struct { XrGuestThread *thread; XrImports *imports; XrIcallTable *calls; } SyncJob;
static int sync_worker(void *arg){
    SyncJob *job=arg;
    CPUContext cpu={0};
    if(!xr_recomp_attach(&cpu,job->thread,job->imports,job->calls))return 1;
    uint32_t sp=g_esp;
    bool ok=true;
    for(unsigned n=1;n<=IRQ_ROUNDS && ok;n++){
        MEM_WRITE32(IRQ_WORD,n);
        PUSH32(g_esp,IRQ_WORD);PUSH32(g_esp,0x1101c);PUSH32(g_esp,0x7700);PUSH32(g_esp,0);
        ok=xr_recomp_try_icall(0xfe000000u+153*4)&&g_eax==1&&g_esp==sp&&MEM8(g_fs_base+0x24)==0;
        atomic_store(&irq_done,n);
        if(ok)ok=irq_wait(&irq_ack,n);
    }
    return xr_recomp_detach(&cpu)&&ok?0:2;
}
static void bugcheck_entry(void){PUSH32(g_esp,0x1234);PUSH32(g_esp,0);xr_recomp_icall(0xfe000000u+95*4);MEM32(0x7688)=1;g_esp+=4;}
static void shutdown_note(void){uint32_t count=MEM32(0x7a00);MEM32(0x7a04+4*count)=MEM32(g_esp+4);MEM32(0x7a00)=count+1;g_esp+=8;}
static void seh_handler(void){uint32_t record=MEM32(g_esp+4),frame=MEM32(g_esp+8);MEM32(0x7a20)=MEM32(record+4);MEM32(0x7a24)=frame;g_eax=(MEM32(record+4)&2)?1:0;g_esp+=4;}
static void firmware_exit(void){
    PUSH32(g_esp,MEM32(0x7504));PUSH32(g_esp,0);xr_recomp_icall(0xfe000000u+49*4);
    MEM32(0x7500)=1;g_esp+=4; /* must never return from firmware request */
}
static void manual_b(void){g_eax=42;g_esp+=4;}
typedef struct {uint32_t port,width,value,reads,writes;} Port;
static bool read_port(void *p,uint32_t a,unsigned n,uint64_t *v){Port *s=p;if(a!=0xcfc)return false;s->port=a;s->width=n;s->reads++;*v=s->value;return true;}
static bool write_port(void *p,uint32_t a,unsigned n,uint64_t v){Port *s=p;if(a!=0xcf8)return false;s->port=a;s->width=n;s->writes++;s->value=(uint32_t)v;return true;}
static void sentinel_indirect(void){
    uint32_t ret;CHECK(g_ebp==g_esp+4&&MEM32(g_esp)==XR_ENTRY_RETURN_SENTINEL);
    POP32(g_esp,ret);RECOMP_ICALL(ret);CHECK(false);
}
typedef struct {uint32_t offset,width,reads,writes;uint64_t value;} BusProbe;
static bool bus_read(void *p,uint32_t a,unsigned n,uint64_t *v){BusProbe *b=p;b->offset=a;b->width=n;b->reads++;*v=b->value;return true;}
static bool bus_write(void *p,uint32_t a,unsigned n,uint64_t v){BusProbe *b=p;b->offset=a;b->width=n;b->writes++;b->value=v;return true;}
static void fault_entry(void){
    uint32_t va=MEM_READ32(0x7400),mode=MEM_READ32(0x7404);
    if(mode==0)g_eax=MEM_READ32(va);
    else if(mode==1)MEM_WRITE32(va,0x12345678);
    else if(mode==2)(void)XBOX_PTR_BYTES(va,32);
    else if(mode==3){g_esi=0x7410;g_edi=va;g_ecx=2;g_df=0;xr_recomp_rep_move(4);}
    else if(mode==5){g_esp=xr_recomp_current()->thread->stack+xr_recomp_current()->thread->stack_size;MEM_WRITE32(va,1);}
    else {g_esi=va;g_edi=0x7420;g_ecx=2;g_df=0;xr_recomp_rep_move(4);}
    MEM_WRITE32(0x7408,1);g_esp+=4;
}
static void sentinel_corrupt(void){MEM32(g_esp)=0;g_esp+=4;}
static void io_dispatch(void){
    uint32_t dev=MEM32(g_esp+4),irp=MEM32(g_esp+8);
    XrImports *r=xr_recomp_current()->imports;
    g_eax=xr_io_import(r,83,(uint32_t[]){dev,irp,0,0})?XR_IO_INVALID_REQUEST:XR_IO_PENDING;
    g_esp+=12;
}
static void io_start(void){MEM32(0x7e10)=MEM32(g_esp+8);g_esp+=12;}
static void io_completion(void){MEM32(0x7e14)=MEM32(g_esp+12);g_eax=0;g_esp+=16;}
static void io_tests(XrImports *r){
    XrMemory *m=r->memory;
    CHECK(xr_nt_device_create(r->nt,m,r->pages,0x7f00,0,0,7,0,0x7e00)==0);
    uint32_t dev=MEM32(0x7e00);if(!dev)return;
    MEM32(0x7f00)=0x11030;MEM32(0x7f00+12+8)=0x1102c;
    CHECK(xr_ke_initialize_event(r->nt,0x7e20,true,false)==0);
    CHECK(xr_ke_initialize_event(r->nt,0x7e40,true,false)==0);
    uint32_t a=xr_io_import(r,62,(uint32_t[]){2,dev,0x7e80,4,0,0x7e20,0x7e60});
    uint32_t b=xr_io_import(r,62,(uint32_t[]){2,dev,0x7e90,4,0,0x7e40,0x7e68});
    CHECK(a&&b);if(!a||!b)return;
    CHECK(xr_io_set_completion(r,a,0x11034,0xabcdef,0x40)==0);
    uint32_t sp=g_esp;g_ecx=dev;g_edx=a;PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+86*4)&&g_eax==XR_IO_PENDING&&g_esp==sp&&MEM32(0x7e10)==a);
    g_ecx=dev;g_edx=b;PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+86*4)&&g_eax==XR_IO_PENDING&&MEM32(0x7e10)==a);
    CHECK(MEM32(dev+0x2c)==b+0x3c&&MEM32(dev+0x10)==a);
    CHECK(xr_io_import(r,359,(uint32_t[]){b})==0);
    MEM32(a+XR_IRP_STATUS)=0;MEM32(a+XR_IRP_STATUS+4)=4;g_ecx=a;g_edx=0;PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+87*4)&&g_eax==0&&g_esp==sp);
    CHECK(MEM32(0x7e14)==0xabcdef&&MEM32(0x7e60)==0&&MEM32(0x7e64)==4);
    int64_t poll=0;CHECK(xr_ke_wait_for_single_object(r->nt,0x7e20,&poll)==0);
    CHECK(xr_io_import(r,81,(uint32_t[]){dev,0})==0&&MEM32(0x7e10)==b&&MEM32(dev+0x10)==b);
    MEM32(b+XR_IRP_STATUS)=0;MEM32(b+XR_IRP_STATUS+4)=4;
    g_ecx=b;g_edx=0;PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+87*4)&&g_eax==0);
    CHECK(xr_ke_wait_for_single_object(r->nt,0x7e40,&poll)==0);
    CHECK(xr_io_import(r,81,(uint32_t[]){dev,0})==0&&MEM32(dev+0x10)==0);
    CHECK(xr_ke_remove_event(r->nt,0x7e20)==0&&xr_ke_remove_event(r->nt,0x7e40)==0);
    CHECK(xr_nt_device_delete(r->nt,m,r->pages,dev)==0);
}
static void run(XrMemory *m,const char *root){
    XrGuestPages *pages=xr_pages_create(m,0x200000,0x200000);XrMounts mounts={root,root,root,root};XrNt *nt=xr_nt_create(&mounts);
    XrGuestThread t={0},other={0};CPUContext ctx={0};XrImports imports={m,nt,pages};XrIcallTable *calls=xr_icall_create(20);
    CHECK(pages&&nt&&calls);if(!pages||!nt||!calls)goto done;
    uint32_t tlsdir[]={0x7510,0x7518,0x750c,0,16,0};
    for(unsigned i=0;i<6;i++)CHECK(xr_guest_store(m,0x75a0+i*4,4,tlsdir[i]));
    CHECK(xr_guest_store(m,0x7510,4,0x11335577));CHECK(xr_guest_store(m,0x7514,4,0x22446688));
    CHECK(xr_thread_guest_init_tls_directory(&t,m,pages,65536,0x75a0));CHECK(xr_thread_guest_init(&other,m,pages,65536,0,0,0));
    CHECK(xr_icall_add_manual(calls,0x11000,manual_a));CHECK(xr_icall_add_manual(calls,0x11004,manual_b));
    CHECK(xr_icall_add_manual(calls,0x1100c,manual_dpc));CHECK(xr_icall_add_manual(calls,0x11010,system_worker));CHECK(xr_icall_add_manual(calls,0x11018,firmware_exit));CHECK(!xr_icall_lookup_manual(calls,0x11000));CHECK(xr_icall_add_manual(calls,0x1101c,interrupt_sync));CHECK(xr_icall_add_manual(calls,0x11020,bugcheck_entry));CHECK(xr_icall_add_manual(calls,0x11024,shutdown_note));CHECK(xr_icall_add_manual(calls,0x11028,seh_handler));CHECK(xr_icall_add_manual(calls,0x1102c,io_dispatch));CHECK(xr_icall_add_manual(calls,0x11030,io_start));CHECK(xr_icall_add_manual(calls,0x11034,io_completion));CHECK(xr_icall_add_manual(calls,0x11038,sentinel_indirect));CHECK(xr_icall_add_manual(calls,0x1103c,sentinel_corrupt));CHECK(xr_icall_add_manual(calls,0x11040,fault_entry));CHECK(xr_icall_add_manual(calls,0x11044,gpu_isr));CHECK(xr_icall_add_manual(calls,0x11048,apu_test_isr));CHECK(xr_icall_add_manual(calls,0x1104c,usb_test_isr));CHECK(xr_icall_seal(calls));
    bool attached=xr_recomp_attach(&ctx,&t,&imports,calls);CHECK(attached);if(!attached)goto done;
    CHECK(xr_guest_current(OS_THREAD_SPECIFIC_10)==&t&&g_mxcsr==0x1f80);
    MEM32(0x6080)=g_mxcsr;CHECK(MEM32(0x6080)==0x1f80);
    CHECK(xr_recomp_set_mxcsr(0x3f80,0x1000)&&g_mxcsr==0x3f80);
    CHECK(!xr_recomp_set_mxcsr(0x10000,0x1001)&&g_mxcsr==0x3f80);
    uint32_t initial_sp=g_esp,code=99;
    CHECK(xr_pages_protection(pages,t.stack-4096)==1&&xr_pages_protection(pages,t.stack+t.stack_size)==1);
    uint32_t logical=MEM_READ32(g_fs_base+4),guard=t.stack+t.stack_size;
    CHECK(guard-logical==XR_GUEST_STACK_HEADROOM&&guard-g_esp>=XR_GUEST_STACK_HEADROOM);
    CHECK(xr_pages_protection(pages,logical)==4&&xr_memory_access(m,logical,XR_GUEST_STACK_HEADROOM,XR_ACCESS_READ|XR_ACCESS_WRITE));
    MEM_WRITE32(logical,0xdecafbad);MEM_WRITE32(guard-4,0x11223344);
    CHECK(MEM_READ32(logical)==0xdecafbad&&MEM_READ32(guard-4)==0x11223344);
    CHECK(MEM_READ32(0x80000000u+logical)==0xdecafbad&&!xr_memory_access(m,0x80000000u+guard,4,XR_ACCESS_WRITE));MEM_WRITE32(0xf0000000u+logical,0xdecafbad);CHECK(MEM_READ32(0x80000000u+logical)==0xdecafbad&&!xr_memory_access(m,0xf0000000u+guard,4,XR_ACCESS_WRITE));
    CHECK(other.stack+other.stack_size-other.frame.esp>=XR_GUEST_STACK_HEADROOM);
    g_esp=t.stack-4;CHECK(!xr_recomp_try_icall(0x11000));g_esp=t.stack+t.stack_size+4;CHECK(!xr_recomp_try_icall(0x11000));g_esp=initial_sp;
    CHECK(!xr_recomp_try_icall(XR_ENTRY_RETURN_SENTINEL));
    CHECK(xr_recomp_run_entry(0x11038,NULL,0,&code)&&code==0&&g_esp==initial_sp);
    CHECK(!xr_recomp_run_entry(0x1103c,NULL,0,&code)&&g_esp==initial_sp);
    BusProbe nv={0},apu={0};xr_memory_bind(m,(XrMmioDevice){&nv,bus_read,bus_write},(XrMmioDevice){&apu,bus_read,bus_write});
    MEM_WRITE8(0xfd000010,0x1ab);CHECK(nv.offset==0x10&&nv.width==1&&nv.value==0xab&&MEM_READ8(0xfd000010)==0xab);
    MEM_WRITE16(0xfe800012,0xbeef);CHECK(apu.offset==0x12&&apu.width==2&&MEM_READ16(0xfe800012)==0xbeef);
    MEM_WRITE32(0xfd000020,0x12345678);CHECK(MEM_READ32(0xfd000020)==0x12345678&&nv.width==4);
    MEM_WRITE64(0xfe800020,UINT64_C(0x1122334455667788));CHECK(MEM_READ64(0xfe800020)==UINT64_C(0x1122334455667788)&&apu.width==8);
    CHECK(nv.reads==2&&nv.writes==2&&apu.reads==2&&apu.writes==2);
    /* Real thunk, generated-code MEM macros, and direct device agree. */
    PUSH32(g_esp,0x204);PUSH32(g_esp,0x80000);PUSH32(g_esp,XR_APU_BASE);PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+177*4)&&g_esp==initial_sp&&g_eax>=XR_MMIO_ALIAS_BASE);
    uint32_t a_alias=g_eax;
    MEM_WRITE32(a_alias+4,0xdeadbeef);CHECK(MEM_READ32(a_alias+4)==0xdeadbeef&&apu.offset==4&&apu.value==0xdeadbeef);
    CHECK(MEM_READ32(XR_APU_BASE+4)==0xdeadbeef);
    PUSH32(g_esp,0x80000);PUSH32(g_esp,a_alias);PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+183*4)&&g_eax==0&&g_esp==initial_sp);
    uint64_t invalid_alias_read=0;CHECK(!xr_guest_load(m,a_alias,4,&invalid_alias_read));
    const XrMmioRegion ids[]={XR_MMIO_AC97,XR_MMIO_OHCI0,XR_MMIO_OHCI1,XR_MMIO_NIC};
    const uint32_t bases[]={XR_AC97_BASE,XR_OHCI0_BASE,XR_OHCI1_BASE,XR_NIC_BASE};
    const uint32_t sizes[]={0x10000,0x1000,0x1000,0x10000};BusProbe devices[4]={0};
    uint64_t raw=0;
    for(unsigned i=0;i<4;i++){
        CHECK(xr_memory_mmio_region(bases[i],4)==ids[i]&&xr_memory_mmio_region(bases[i]+sizes[i]-4,4)==ids[i]);
        CHECK(xr_memory_mmio_region(bases[i]+sizes[i]-4,8)==XR_MMIO_NONE&&!xr_guest_load(m,bases[i],4,&raw));
        CHECK(xr_memory_bind_device(m,ids[i],(XrMmioDevice){&devices[i],bus_read,bus_write}));
        MEM_WRITE32(bases[i]+4,0x12340000+i);CHECK(MEM_READ32(bases[i]+4)==0x12340000+i&&devices[i].offset==4&&devices[i].reads==1&&devices[i].writes==1);
        CHECK(!xr_ram_span(m,bases[i],4)&&xr_guest_store(m,bases[i]+1,4,1)==(i==0||i==3));
        uint32_t va=0;CHECK(xr_pages_map_io(pages,bases[i],sizes[i],4,&va)&&va>=XR_MMIO_ALIAS_BASE);
        MEM_WRITE32(va+8,0x56780000+i);CHECK(MEM_READ32(va+8)==0x56780000+i&&devices[i].offset==8);
        CHECK(!xr_guest_load(m,va+sizes[i]-2,4,&raw)&&xr_guest_store(m,va+1,4,1)==(i==0||i==3));
        CHECK(xr_pages_unmap_io(pages,va,sizes[i])&&!xr_guest_load(m,va,4,&raw));
        CHECK(xr_memory_bind_device(m,ids[i],(XrMmioDevice){0})&&!xr_guest_load(m,bases[i],4,&raw));
    }
    uint32_t unbound=0;CHECK(xr_pages_map_io(pages,XR_NIC_BASE,4,4,&unbound)&&!xr_guest_load(m,unbound,4,&raw));
    CHECK(xr_pages_unmap_io(pages,unbound,4));
    uint32_t slots[XR_MMIO_ALIAS_COUNT];bool all=true;
    for(unsigned i=0;i<XR_MMIO_ALIAS_COUNT;i++)if(!xr_pages_map_io(pages,XR_NV2A_BASE,4,4,&slots[i])){all=false;break;}
    CHECK(all&&!xr_pages_map_io(pages,XR_NV2A_BASE,4,4,&unbound));
    xr_memory_reset_mmio(m);CHECK(!xr_guest_load(m,XR_MMIO_ALIAS_BASE,4,&raw));
    CHECK(xr_pages_map_io(pages,XR_NV2A_BASE,4,4,&unbound)&&xr_pages_unmap_io(pages,unbound,4));
    CHECK(xr_memory_mmio_region(XR_APU_BASE+0x7fffc,4)==XR_MMIO_APU&&xr_memory_mmio_region(XR_APU_BASE+0x80000,4)==XR_MMIO_NONE);
    CHECK(xr_memory_mmio_region(0x83fffffc,4)==XR_MMIO_NONE);
    MEM_WRITEF(0x7410,2.5f);CHECK(MEM_READF(0x7410)==2.5f);MEM_WRITED(0x7418,-3.5);CHECK(MEM_READD(0x7418)==-3.5);
    MEM_WRITE8(0x7410,0xaa);g_esi=0x7410;g_edi=0x7411;g_ecx=5;g_df=0;xr_recomp_rep_move(1);
    CHECK(g_ecx==0&&MEM_READ32(0x7411)==0xaaaaaaaa&&MEM_READ8(0x7415)==0xaa);
    g_edi=0x741f;g_ecx=3;g_eax=0x56;g_df=1;xr_recomp_rep_store(1);
    CHECK(g_ecx==0&&g_edi==0x741c&&MEM_READ8(0x741d)==0x56&&MEM_READ8(0x741f)==0x56);
    xr_memory_bind(m,(XrMmioDevice){0},(XrMmioDevice){0});
    char faultlog[512];snprintf(faultlog,sizeof faultlog,"%s/xr-memory-fault-contract.log",root);
    FILE *faultfile=fopen(faultlog,"w");CHECK(faultfile&&xr_telemetry_begin(faultfile));
    const uint32_t faults[][2]={{0,0},{0,1},{0xfd000010,0},{0xfe800010,1},{0xfe8ffffc,0},{0xfffffffcu,0},
        {t.stack-4,1},{t.stack+t.stack_size-8,2},{t.stack+t.stack_size-4,3},{t.stack+t.stack_size-4,4},{0,5},{XR_AC97_BASE,0},{XR_OHCI0_BASE,1}};
    for(unsigned i=0;i<sizeof faults/sizeof faults[0];i++){
        MEM_WRITE32(0x7400,faults[i][0]);MEM_WRITE32(0x7404,faults[i][1]);MEM_WRITE32(0x7408,0);
        CHECK(xr_recomp_run_entry(0x11040,NULL,0,&code)&&code==0xc0000005u&&g_esp==initial_sp&&MEM_READ32(0x7408)==0);
    }
    if(faultfile){xr_telemetry_end();fclose(faultfile);}
    faultfile=fopen(faultlog,"r");CHECK(faultfile!=NULL);
    if(faultfile){char line[512];unsigned valid=0,invalid=0;while(fgets(line,sizeof line,faultfile)){
        if(strstr(line,"telemetry=mem_fault")&&strstr(line,"top_ret=fffffff0 top_ret_valid=1"))valid++;
        if(strstr(line,"telemetry=mem_fault")&&strstr(line,"top_ret=00000000 top_ret_valid=0"))invalid++;
    }fclose(faultfile);CHECK(valid==12&&invalid==1);}
    io_tests(&imports);
    uint32_t sp=g_esp;set_regs(100);CHECK(regs_equal(100)&&g_fs_base==t.fs);
    PUSH32(g_esp,0x7b00);PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+142*4)&&g_eax==0&&g_esp==sp&&g_fp_stack[0]==0&&MEM32(0x7b00)==0x37f);
    g_fp_stack[0]=72.5;g_fp_control_word=0x123;
    PUSH32(g_esp,0x7b20);PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+142*4)&&g_eax==0);
    PUSH32(g_esp,0x7b00);PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+139*4)&&g_eax==XR_NT_INVALID_PARAMETER);
    PUSH32(g_esp,0x7b20);PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+139*4)&&g_eax==0&&g_fp_stack[0]==72.5&&g_fp_control_word==0x123);
    PUSH32(g_esp,0x7b00);PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+139*4)&&g_eax==0&&g_fp_stack[0]==100&&g_fp_top==3&&g_fp_cc==0x4500&&g_esp==sp);
    /* Two synthetic registration frames in the active guest stack. */
    uint32_t frame=sp-24,frame2=sp-16;g_esp=sp-32;
    MEM32(frame)=frame2;MEM32(frame+4)=0x11028;MEM32(frame2)=UINT32_MAX;MEM32(frame2+4)=0x11028;MEM32(g_fs_base)=frame;
    memset(XBOX_PTR_BYTES(0x7c00,80),0,80);MEM32(0x7c00)=0x1234;
    PUSH32(g_esp,0x7c00);PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+302*4)&&g_eax==0&&MEM32(0x7a24)==frame&&MEM32(g_fs_base)==frame&&g_esp==sp-32);
    PUSH32(g_esp,0x5678);PUSH32(g_esp,0);PUSH32(g_esp,0);PUSH32(g_esp,frame2);PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+312*4)&&g_eax==0x5678&&MEM32(g_fs_base)==frame2&&(MEM32(0x7a20)&2)&&g_esp==sp-32);
    MEM32(frame2)=frame2;PUSH32(g_esp,0x7c00);PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+302*4)&&g_eax==XR_NT_INVALID_PARAMETER&&MEM32(g_fs_base)==frame2);
    MEM32(g_fs_base)=UINT32_MAX;g_esp=sp;set_regs(100);
    XrHandle self=0;uint32_t object=0;int32_t old=99;int64_t zero=0;
    CHECK(xr_nt_thread_open(nt,t.kthread,&self)==0);
    XrHandle pseudodup=0;CHECK(xr_nt_duplicate(nt,0xfffffffe,0,&pseudodup)==0&&pseudodup!=self);
    CHECK(xr_nt_wait(nt,pseudodup,&zero)==XR_NT_TIMEOUT&&xr_nt_close(nt,pseudodup)==0);
    CHECK(xr_nt_reference_object(nt,m,self,xr_kernel_data_type(m,259),&object)==0&&object);
    uint32_t pseudo=0;
    CHECK(xr_nt_reference_object(nt,m,0xfffffffe,xr_kernel_data_address(m,259),&pseudo)==0&&pseudo==object);
    CHECK(xr_nt_dereference_object(nt,m,pseudo)==0);
    CHECK(xr_nt_reference_object(nt,m,self,xr_kernel_data_address(m,16),&pseudo)==XR_NT_OBJECT_TYPE_MISMATCH);
    uint32_t usb_intr[]={0x7780,0x11044,0,1,1,0,0};
    CHECK(xr_nt_interrupt_init(nt,m,usb_intr)==0&&xr_nt_interrupt_connect(nt,m,0x7780,true));
    CHECK(xr_nt_interrupt_connect(nt,m,0x7780,false));
    CHECK(xr_nt_wait_many(nt,&self,1,false,true,&zero)==XR_NT_TIMEOUT);
    CHECK(xr_nt_thread_priority(nt,t.kthread,false,0,&old)==0&&old==0);
    CHECK(xr_nt_thread_priority(nt,t.kthread,true,1,&old)==0&&old==0);
    CHECK(xr_nt_thread_priority(nt,object,false,0,&old)==0&&old==1);
    CHECK(xr_nt_thread_priority(nt,t.kthread,true,0,&old)==0&&old==1);
    CHECK(xr_nt_thread_priority(nt,t.kthread,true,16,&old)==XR_NT_INVALID_PARAMETER);
    CHECK(xr_nt_dpc_init(nt,m,0x7000,0x1100c,0x1234)==0);
    CHECK(MEM16(0x7000)==0x13&&MEM32(0x700c)==0x1100c&&MEM32(0x7010)==0x1234);
    CHECK(xr_nt_dpc_init(nt,m,0x7001,0x1100c,0)==XR_NT_INVALID_PARAMETER);
    CHECK(xr_nt_dpc_init(nt,m,0x80000d04,0x1100c,0x1234)==0);
    CHECK(MEM_READ32(0x80000d10)==0x1100c&&MEM_READ32(0x80000d14)==0x1234);
    CHECK(xr_nt_dpc_init(nt,m,0x80000d64,0x1100c,0)==0);
    CHECK(xr_nt_dpc_init(nt,m,0x00000d04,0x1100c,0)==XR_NT_INVALID_PARAMETER);
    CHECK(xr_nt_dpc_insert(nt,0x80000d04,1,2)&&xr_nt_dpc_remove(nt,0x80000d04));

    CHECK(xr_nt_dpc_insert(nt,0x7000,1,2)&&!xr_nt_dpc_insert(nt,0x7000,3,4));
    CHECK(MEM8(0x7002)==1&&MEM32(0x7014)==1&&MEM32(0x7018)==2);
    CHECK(xr_nt_dpc_remove(nt,0x7000)&&!xr_nt_dpc_remove(nt,0x7000)&&MEM8(0x7002)==0);
    CHECK(xr_recomp_pump_dpcs()&&dpc_calls==0);
    CHECK(xr_nt_dpc_insert(nt,0x7000,10,20));
    CHECK(xr_recomp_pump_dpcs()&&dpc_calls==1&&dpc_args[0]==0x7000&&dpc_args[1]==0x1234&&dpc_args[2]==10&&dpc_args[3]==20);
    CHECK(regs_equal(100)&&g_esp==sp&&MEM8(0x7002)==0);
    PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+129*4)&&g_eax==0&&g_esp==sp&&MEM8(g_fs_base+0x24)==2);
    CHECK(xr_nt_dpc_insert(nt,0x7000,11,22)&&xr_recomp_pump_dpcs()&&MEM8(0x7002)==1);
    g_ecx=0;PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+161*4)&&g_esp==sp&&MEM8(g_fs_base+0x24)==0&&MEM8(0x7002)==0);
    g_ecx=4;PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+160*4)&&g_eax==0&&MEM8(g_fs_base+0x24)==4);
    g_ecx=0;PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+161*4)&&MEM8(g_fs_base+0x24)==0);
    uint32_t intr[]={0x7700,0x1101c,0xfeed,7,0x03b6a007,0,0x12345600};
    for(unsigned i=7;i;i--)PUSH32(g_esp,intr[i-1]);
    PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+109*4)&&g_eax==0&&g_esp==sp&&MEM32(0x7708)==7);
    PUSH32(g_esp,0x7700);PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+98*4)&&g_eax==1&&g_esp==sp);
    CHECK(!xr_nt_interrupt_connect(nt,m,0x7700,true));
    PUSH32(g_esp,0xabcdef);PUSH32(g_esp,0x1101c);PUSH32(g_esp,0x7700);PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+153*4)&&g_eax==1&&g_esp==sp&&MEM32(0x7680)==7&&MEM32(0x7684)==0xabcdef&&MEM8(g_fs_base+0x24)==0);
    PUSH32(g_esp,0x7700);PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+100*4)&&g_eax==1&&g_esp==sp);
    CHECK(!xr_nt_interrupt_connect(nt,m,0x7700,false));
    /* A registered GPU ISR is delivered while the guest is blocked, not on
     * CPU1; it acknowledges PGRAPH and signals a real dispatcher header. */
    XrMmioDevice saved_gpu=m->nv2a,saved_apu=m->apu;
    NV2AState *irqgpu=xr_nv2a_create(m);CHECK(irqgpu!=NULL);
    if(irqgpu){
        xr_memory_bind(m,xr_nv2a_bus(irqgpu),saved_apu);
        uint32_t gpuintr[]={0x7700,0x11044,0xfeed,3,3,0,0};
        CHECK(xr_nt_interrupt_init(nt,m,gpuintr)==0&&xr_nt_interrupt_connect(nt,m,0x7700,true));
        CHECK(xr_ke_initialize_event_guest(nt,m,0x76a0,true,false)==0);
        MEM_WRITE32(0xfd000140,1);MEM_WRITE32(0xfd400140,0x10000);xr_nv2a_buffer_notify(irqgpu);
        CHECK(xr_nv2a_irq_pending(m));int64_t limit=-1000000;
        /* CLI preserves arithmetic flags and the pending device level.
         * STI dispatches the registered ISR without a blocking wait. */
        uint32_t flags=g_eflags|0x200u;g_eflags=flags;
        CHECK(xr_are_interrupts_enabled());
        g_eflags&=~0x200u;xr_set_interrupts_enabled(0);
        CHECK(!xr_are_interrupts_enabled()&&g_eflags==(flags&~0x200u));
        CHECK(xr_dispatch_pending_irq()&&xr_nv2a_irq_pending(m));
        int64_t zero=0;CHECK(xr_ke_wait_many_guest(nt,m,(uint32_t[]){0x76a0},1,false,&zero,0,false)==XR_NT_TIMEOUT);
        g_eflags|=0x200u;xr_set_interrupts_enabled(1);
        CHECK(xr_are_interrupts_enabled()&&g_eflags==flags&&!xr_nv2a_irq_pending(m));
        CHECK(xr_ke_wait_many_guest(nt,m,(uint32_t[]){0x76a0},1,false,&limit,0,false)==0);
        /* POPFD restores IF and shares the same delivery boundary. */
        CHECK(xr_ke_initialize_event_guest(nt,m,0x76a0,true,false)==0);
        xr_set_interrupts_enabled(0);xr_nv2a_buffer_notify(irqgpu);
        CHECK(xr_dispatch_pending_irq()&&xr_nv2a_irq_pending(m));
        recomp_popfd(flags);
        CHECK(xr_are_interrupts_enabled()&&!xr_nv2a_irq_pending(m));
        CHECK(xr_ke_wait_many_guest(nt,m,(uint32_t[]){0x76a0},1,false,&zero,0,false)==0);
        CHECK(MEM32(0x7690)==0x7700&&MEM32(0x7694)==0xfeed&&MEM32(0x7698)==3&&MEM8(g_fs_base+0x24)==0&&g_esp==sp);
        CHECK(!xr_nv2a_irq_pending(m)&&xr_nt_interrupt_connect(nt,m,0x7700,false));
        /* Real MCPX APU notification: vector 5 must be delivered, not USB 1. */
        xr_memory_bind_device(m,XR_MMIO_APU,(XrMmioDevice){0});
        XrApuMmio *audio=xr_apu_mmio_create(m);CHECK(audio!=NULL);
        if(audio){
            uint32_t ai[]={0x7700,0x11048,0,5,5,0,0},ui[]={0x7780,0x1104c,0,1,1,0,0};
            CHECK(xr_nt_interrupt_init(nt,m,ai)==0&&xr_nt_interrupt_connect(nt,m,0x7700,true));
            CHECK(xr_nt_interrupt_init(nt,m,ui)==0&&xr_nt_interrupt_connect(nt,m,0x7780,true));
            MEM_WRITE32(0xfe80202c,0x9000);MEM_WRITE32(0xfe80115c,0x9800);
            MEM_WRITE32(0xfe801504,0x8000);MEM_WRITE32(0xfe801100,0);MEM_WRITE32(0xfe801004,0x71);
            MEM_WRITE32(0x9004,0x5000e0c3);MEM_WRITE32(0x905c,31);MEM_WRITE32(0x907c,0);
            MEM_WRITE32(0xfe820120,0x10000);MEM_WRITE32(0xfe820124,0x22000000);
            xr_set_interrupts_enabled(0);xr_sleep_ns(3000000);xr_apu_tick(audio);
            CHECK(xr_apu_irq_pending(m)&&MEM_READ16(0x982e)==0x0101);
            CHECK(xr_dispatch_pending_irq()&&apu_isr_calls==0&&usb_isr_calls==0);
            xr_set_interrupts_enabled(1);
            CHECK(apu_isr_calls==1&&apu_isr_irql==5&&apu_idle_handle==0&&usb_isr_calls==0);
            CHECK(!xr_apu_irq_pending(m)&&MEM_READ8(g_fs_base+0x24)==0&&g_esp==sp);
            SyncJob sync={&other,&imports,calls};
            XrThread *irq_thread=xr_thread_start(sync_worker,&sync,128*1024,16);
            CHECK(irq_thread!=NULL);
            if(irq_thread){
                for(unsigned round=1;round<=IRQ_ROUNDS;round++){
                    bool entered=irq_wait(&irq_entered,round);
                    CHECK(entered);
                    if(!entered)break;
                    /* The ISR acknowledges the trap but does not unlink
                     * the retired head. Reset TVL2D before reusing voice 0. */
                    MEM_WRITE32(0xfe802054,0xffff);
                    MEM_WRITE32(0x905c,31);MEM_WRITE32(0x907c,0);
                    MEM_WRITE32(0xfe820120,0x10000);MEM_WRITE32(0xfe820124,0x22000000);
                    xr_sleep_ns(3000000);xr_apu_tick(audio);
                    CHECK(xr_apu_irq_pending(m));
                    CHECK(xr_dispatch_pending_irq() && xr_apu_irq_pending(m) && apu_isr_calls==round);
                    atomic_store(&irq_release,round);
                    CHECK(irq_wait(&irq_done,round));
                    CHECK(xr_dispatch_pending_irq() && !xr_apu_irq_pending(m));
                    CHECK(apu_isr_calls==round+1 && apu_isr_irql==5 && !usb_isr_calls);
                    CHECK(MEM_READ32(IRQ_WORD)==0 && MEM8(g_fs_base+0x24)==0 && g_esp==sp);
                    atomic_store(&irq_ack,round);
                }
                int rc=-1;
                CHECK(xr_thread_join(&irq_thread,&rc)&&rc==0);
            }
            CHECK(xr_nt_interrupt_connect(nt,m,0x7700,false)&&xr_nt_interrupt_connect(nt,m,0x7780,false));
            xr_apu_mmio_destroy(audio);
        }
        xr_memory_bind(m,saved_gpu,saved_apu);xr_nv2a_destroy(irqgpu);
    }
    memcpy(XBOX_PTR_BYTES(0x7800,9),"dbg %x\n",8);
    PUSH32(g_esp,0x1234);PUSH32(g_esp,0x7800);PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+8*4)&&g_eax==0&&g_esp==sp-8);g_esp=sp;
    dpc_calls--;set_regs(100);
    CHECK(xr_ke_timer_init(nt,0x7100,false)==0);
    CHECK(xr_ke_timer_set_dpc(nt,0x7100,0,0,0x7000,NULL)==0);
    CHECK(xr_recomp_pump_dpcs()&&dpc_calls==2&&dpc_args[2]==0&&dpc_args[3]==0);
    CHECK(xr_recomp_pump_dpcs()&&dpc_calls==2);
    CHECK(xr_ke_timer_set_dpc(nt,0x7100,-10000000,0,0x7000,NULL)==0);
    bool canceled=false;CHECK(xr_ke_timer_cancel(nt,0x7100,&canceled)==0&&canceled);
    CHECK(xr_recomp_pump_dpcs()&&dpc_calls==2);
    /* Real guest worker creation through the ten-argument thunk. */
    uint32_t root_slot=MEM32(g_fs_base+4)+MEM32(0x750c)*4;
    uint32_t root_data=MEM_READ32(root_slot);CHECK(root_slot==t.tls&&root_data==t.tls+4);
    CHECK(MEM_READ32(root_data)==0x11335577&&MEM_READ32(root_data+4)==0x22446688);
    MEM_WRITE32(root_data+8,0x1234);
    /* Explicit size includes the slot; the guest's XAPI supplies the index. */
    MEM32(0x750c)=0u-48/4;
    uint32_t args[10]={0x7200,0,65536,48,0x7204,0x7300,0x12345678,0,0,0x11010};
    for(unsigned i=10;i;i--){PUSH32(g_esp,args[i-1]);}PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+255*4)&&g_eax==0&&g_esp==sp);
    XrHandle child=MEM32(0x7200);CHECK(child&&MEM32(0x7204)==child);
    int64_t second=-10000000;
    CHECK(xr_nt_wait(nt,child,&second)==0);
    CHECK(MEM32(0x7300)==0x12345678&&MEM32(0x7304)!=t.fs&&MEM32(0x7308)!=t.kthread&&MEM32(0x7310)==0);
    CHECK(MEM32(0x7338)==1);
    CHECK(MEM32(0x7324)!=root_slot&&MEM32(0x7328)==MEM32(0x7324)+4);
    CHECK(MEM32(0x732c)==0x11335577&&MEM32(0x7330)==0&&MEM32(0x7334)==5);
    CHECK(MEM_READ32(root_data+8)==0x1234);
    MEM32(0x750c)=0u-t.tls_block_bytes/4;args[3]=t.tls_block_bytes;
    CHECK(MEM32(0x7318)==2&&MEM32(0x731c)==OS_THREAD_ATTRIB_AFFINITY_CPU2&&MEM32(0x7320)==1);
    /* Returning root must not close the group while its child creates a grandchild. */
    args[5]=0x7b00;args[6]=0xd456;args[3]=48;MEM32(0x7b14)=0xffffffff;MEM32(0x7b40)=0;
    for(unsigned i=10;i;i--)PUSH32(g_esp,args[i-1]);
    PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+255*4)&&g_eax==0);
    XrHandle parent=MEM32(0x7200);
    CHECK(xr_recomp_drain_workers(NULL)&&MEM32(0x7b14)==0&&MEM32(0x7b40)==0xabcd);
    CHECK(xr_nt_close(nt,parent)==0);args[5]=0x7300;args[6]=0x12345678;args[3]=t.tls_block_bytes;
    uint32_t childobj=0;CHECK(xr_nt_reference_object(nt,m,child,xr_kernel_data_type(m,259),&childobj)==0&&MEM32(childobj+4)==1);
    CHECK(xr_nt_close(nt,child)==0&&xr_nt_dereference_object(nt,m,childobj)==0);
    args[6]=0xabcdef;args[5]=0x7340;
    for(unsigned i=10;i;i--){PUSH32(g_esp,args[i-1]);}PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+255*4)&&g_eax==0&&g_esp==sp);
    child=MEM32(0x7200);CHECK(xr_nt_wait(nt,child,&second)==0&&MEM32(0x7340)==0xabcdef);
    CHECK(xr_nt_close(nt,child)==0);
    CHECK(xr_nt_critical_init(nt,0x7d80)==0);
    args[6]=0xc119;args[5]=0x7340;MEM32(0x7354)=0xffffffff;
    for(unsigned i=10;i;i--)PUSH32(g_esp,args[i-1]);
    PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+255*4)&&g_eax==0);
    child=MEM32(0x7200);CHECK(xr_nt_wait(nt,child,&second)==0&&MEM32(0x7354)==0);
    CHECK(xr_nt_critical_init(nt,0x7d80)==0);
    CHECK(xr_nt_critical_enter(nt,0x7d80)==0&&xr_nt_critical_leave(nt,0x7d80)==0);
    CHECK(xr_nt_close(nt,child)==0);
    args[7]=1;args[5]=0x7380;args[6]=0xcafe;
    for(unsigned i=10;i;i--){PUSH32(g_esp,args[i-1]);}PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+255*4)&&g_eax==0&&g_esp==sp);
    child=MEM32(0x7200);CHECK(xr_nt_wait(nt,child,&zero)==XR_NT_TIMEOUT&&MEM32(0x7380)==0);
    uint32_t suspended=0;CHECK(xr_nt_reference_object(nt,m,child,xr_kernel_data_type(m,259),&suspended)==0);
    uint32_t suspend_count=0;CHECK(xr_nt_thread_resume(nt,suspended,true,true,&suspend_count)==0&&suspend_count==1);
    CHECK(xr_nt_wait(nt,child,&second)==0&&MEM32(0x7380)==0xcafe&&MEM32(0x7394)==XR_NT_ALERTED);
    CHECK(xr_nt_close(nt,child)==0&&xr_nt_dereference_object(nt,m,suspended)==0);
    XrHandle mutant=0;CHECK(xr_nt_create_mutant(nt,true,&mutant)==0);
    CHECK(xr_nt_wait(nt,mutant,&zero)==0);
    int32_t prior=0;CHECK(xr_nt_mutant_release(nt,mutant,false,false,&prior)==0&&prior==-1);
    CHECK(xr_nt_mutant_release(nt,mutant,false,false,&prior)==0&&prior==0);
    CHECK(xr_nt_mutant_release(nt,mutant,false,false,&prior)==XR_NT_MUTANT_NOT_OWNED);
    CHECK(xr_ke_initialize_mutant_guest(nt,m,0x7400,true)==0&&MEM32(0x7404)==0&&MEM32(0x7418)==t.kthread);
    CHECK(xr_ke_wait_for_single_object(nt,0x7400,&zero)==0&&MEM32(0x7404)==UINT32_MAX);
    CHECK(xr_nt_mutant_release(nt,0x7400,true,false,&prior)==0&&prior==-1);
    CHECK(xr_nt_mutant_release(nt,0x7400,true,false,&prior)==0&&MEM32(0x7404)==1&&MEM32(0x7418)==0);
    MEM32(0x73d8)=mutant;args[7]=0;args[5]=0x73c0;args[6]=0xbeef;
    for(unsigned i=10;i;i--){PUSH32(g_esp,args[i-1]);}PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+255*4)&&g_eax==0&&g_esp==sp);
    child=MEM32(0x7200);CHECK(xr_nt_wait(nt,child,&second)==0&&MEM32(0x73d4)==0);
    CHECK(xr_nt_wait(nt,mutant,&zero)==XR_NT_ABANDONED);
    CHECK(xr_nt_mutant_release(nt,mutant,false,false,&prior)==0&&xr_nt_close(nt,mutant)==0&&xr_nt_close(nt,child)==0);
    args[7]=0;args[5]=0x7480;args[6]=0xa1e7;
    for(unsigned i=10;i;i--){PUSH32(g_esp,args[i-1]);}PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+255*4)&&g_eax==0&&g_esp==sp);
    child=MEM32(0x7200);uint32_t alert_obj=0;CHECK(xr_nt_reference_object(nt,m,child,xr_kernel_data_type(m,259),&alert_obj)==0);
    xr_sleep_ns(20000000);CHECK(xr_nt_wait(nt,child,&zero)==XR_NT_TIMEOUT);
    PUSH32(g_esp,1);PUSH32(g_esp,alert_obj);PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+93*4)&&g_eax==0&&g_esp==sp);
    CHECK(xr_nt_wait(nt,child,&second)==0&&MEM32(0x7494)==XR_NT_ALERTED);
    CHECK(xr_nt_close(nt,child)==0&&xr_nt_dereference_object(nt,m,alert_obj)==0);
    bool alerted=false;CHECK(xr_nt_thread_alert(nt,t.kthread,1,&alerted)==0&&!alerted);
    CHECK(xr_nt_delay(nt,0,0,true)==0&&xr_nt_delay(nt,0,1,true)==XR_NT_ALERTED&&xr_nt_delay(nt,0,1,true)==0);
    XrHandle pulse=0;CHECK(xr_nt_create_event(nt,true,false,&pulse)==0);
    CHECK(xr_nt_pulse_event(nt,pulse,false,NULL)==0&&xr_nt_wait(nt,pulse,&zero)==XR_NT_TIMEOUT&&xr_nt_close(nt,pulse)==0);
    args[7]=0;args[9]=0x11014;
    for(unsigned i=10;i;i--){PUSH32(g_esp,args[i-1]);}PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+255*4)&&g_eax==XR_NT_INVALID_PARAMETER&&g_esp==sp);
    set_regs(100);
    Job job={&other,&imports};XrThread *th=xr_thread_start(worker,&job,128*1024,16);CHECK(th!=NULL);
    if(th){int rc=-1;CHECK(xr_thread_join(&th,&rc)&&rc==0);}
    CHECK(regs_equal(100)&&g_mxcsr==0x1f80&&g_esp==sp&&g_fs_base==t.fs&&other.frame.eax==500);
    recomp_func_t a=recomp_lookup_manual(0x11000),b=recomp_lookup_manual(0x11004);
    CHECK(a==manual_a&&b==manual_b&&!recomp_lookup_manual(0x11008));
    if(a&&b){PUSH32(g_esp,10);PUSH32(g_esp,0x1234);a();CHECK(g_eax==11&&g_esp==sp);PUSH32(g_esp,0x1234);b();CHECK(g_eax==42&&g_esp==sp);}
    PUSH32(g_esp,99);PUSH32(g_esp,0x1234);CHECK(xr_recomp_try_icall(0x11000)&&g_eax==100&&g_esp==sp);
    recomp_func_t freq=recomp_lookup_kernel(0xfe000000u+127*4),close=recomp_lookup_kernel(0xfe000000u+187*4);
    CHECK(freq&&close&&freq!=close&&!recomp_lookup_kernel(0xfe003ffcu)&&!recomp_lookup_kernel(0xfe000001u));
#define XR_IMPORT(o,n,name) CHECK(recomp_lookup_kernel(0xfe000000u+4u*(o))!=NULL&&xr_import_supported(o));
#include "xr_import_ordinals.inc"
#undef XR_IMPORT
    if(freq){PUSH32(g_esp,0x1234);freq();CHECK(g_esp==sp&&g_eax==OSTimerClockSpeed&&g_edx==0&&t.frame.eax==g_eax);}
    if(close){XrHandle h=0;CHECK(xr_nt_create_event(nt,true,false,&h)==XR_NT_OK);PUSH32(g_esp,h);PUSH32(g_esp,0x1234);close();CHECK(g_esp==sp&&g_eax==XR_NT_OK&&xr_nt_close(nt,h)!=XR_NT_OK);}
    uint32_t cpu[4];xbox_Cpuid(0,0,cpu);CHECK(cpu[0]==2&&cpu[1]==0x756e6547u&&cpu[2]==0x6c65746eu&&cpu[3]==0x49656e69u);
    xbox_Cpuid(1,0,cpu);CHECK(cpu[0]==0x683&&!(cpu[3]&0x03800000u));xbox_Cpuid(0x80000000u,0,cpu);CHECK(cpu[0]==0x03020101u);
    uint64_t before=xbox_ReadTimeStampCounter(),host_before=(uint64_t)OSGetSystemTime();xr_sleep_ns(20000000);uint64_t host_after=(uint64_t)OSGetSystemTime(),after=xbox_ReadTimeStampCounter();CHECK(after>before&&after-before>=10000000u&&after-before<733333333u);
    uint64_t expected=(host_after-host_before)*UINT64_C(733333333)/OSTimerClockSpeed,actual=after-before;
    CHECK(actual>=expected&&actual-expected<7333333u);
    g_xbox_spin_sleep=1;g_xbox_irq_pending=1;before=xbox_ReadTimeStampCounter();RECOMP_SPIN_WAIT(0);CHECK(xbox_ReadTimeStampCounter()>before&&g_xbox_irq_pending==1);g_xbox_irq_pending=0;
    Port port={0};xr_memory_bind_ports(m,(XrPortBus){&port,read_port,write_port});
    xbox_PortOut(0xcf8,0x12345678,4);CHECK(port.writes==1&&port.value==0x12345678&&port.width==4);
    CHECK(xbox_PortIn(0xcfc,2)==0x5678&&port.reads==1&&port.width==2);
    xbox_PortOut(0xcf8,0xabcdef12,1);CHECK(port.value==0x12&&port.writes==2);
    CHECK(xbox_PortIn(0xcfc,3)==UINT32_MAX&&port.reads==1);
    CHECK(xbox_PortIn(0xffff,2)==0xffff&&port.reads==1);
    CHECK(xr_nt_pci_access(nt,m,0,2,0x10,0x7600,4,false)==0&&MEM32(0x7600)==0x80001010u&&port.value==0x80001010u);
    CHECK(xr_nt_pci_access(nt,m,0,256,0,0x7600,4,false)==XR_NT_INVALID_PARAMETER);
    xr_memory_bind_ports(m,(XrPortBus){0});CHECK(xbox_PortIn(0xcfc,1)==0xff);
    CHECK(xr_nt_pci_access(nt,m,0,2,0x10,0x7600,4,false)==XR_NT_NOT_SUPPORTED);
    /* Default NV2A PCI config through the actual six-argument import. */
    uint32_t pci_args[]={1,0,0,0x7600,4,0};
    for(unsigned i=6;i;i--){PUSH32(g_esp,pci_args[i-1]);}PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+46*4)&&g_eax==0&&g_esp==sp&&MEM32(0x7600)==0x02a010deu);
    pci_args[2]=0x4c;pci_args[5]=1;MEM32(0x7600)=0x12345678;
    for(unsigned i=6;i;i--){PUSH32(g_esp,pci_args[i-1]);}PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+46*4)&&g_eax==0&&g_esp==sp);
    pci_args[5]=0;MEM32(0x7600)=0;
    for(unsigned i=6;i;i--){PUSH32(g_esp,pci_args[i-1]);}PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+46*4)&&g_eax==0&&g_esp==sp&&MEM32(0x7600)==0x12345678);
    MEM16(0x7600)=0xaabb;
    CHECK(xr_nt_pci_access(nt,m,1,0,0x4d,0x7600,2,true)==0);
    CHECK(xr_nt_pci_access(nt,m,1,0,0x4c,0x7600,4,false)==0&&MEM32(0x7600)==0x12aabb78);
    MEM32(0x7600)=0xffffffff;
    CHECK(xr_nt_pci_access(nt,m,1,0,0,0x7600,4,true)==0&&xr_nt_pci_access(nt,m,1,0,0,0x7600,4,false)==0&&MEM32(0x7600)==0x02a010deu);
    CHECK(xr_nt_pci_access(nt,m,1,0,255,0x7600,2,false)==XR_NT_INVALID_PARAMETER);
    CHECK(xr_nt_pci_access(nt,m,1,0,0,0,4,false)==XR_NT_INVALID_PARAMETER);
    CHECK(xr_nt_pci_access(nt,m,1,1,0,0x7600,4,false)==XR_NT_NOT_SUPPORTED);
    MEM16(0x1000)=5;MEM16(0x1002)=6;MEM32(0x1004)=0x1010;memcpy(XBOX_PTR_BYTES(0x1010,5),"hello",5);
    char buf[256];unsigned prev=xr_recomp_last_diagnostic(buf,sizeof buf);recomp_debug_service(1,0x1000);CHECK(xr_recomp_last_diagnostic(buf,sizeof buf)==prev+1&&strstr(buf,"hello"));
    recomp_debug_service(1,0);CHECK(xr_recomp_last_diagnostic(buf,sizeof buf)==prev+2&&strstr(buf,"invalid"));
    recomp_unimpl("test instruction",0x1234);CHECK(xr_recomp_last_diagnostic(buf,sizeof buf)==prev+3&&strstr(buf,"test instruction"));
    args[7]=0;args[5]=0x7520;args[6]=0xd123;args[9]=0x11010;
    MEM32(0x7d30)=0x11024;MEM32(0x7d34)=2;
    for(unsigned i=10;i;i--){PUSH32(g_esp,args[i-1]);}PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+255*4)&&g_eax==0);
    child=MEM32(0x7200);CHECK(xr_recomp_quiesce_workers()&&MEM32(0x7534)==0&&xr_nt_wait(nt,child,&zero)==0);
    CHECK(xr_nt_close(nt,child)==0&&xr_nt_shutdown_register(nt,m,0x7d30,0,0,false)==0);
    args[7]=1;args[5]=0x7540;args[6]=0xfeed;args[9]=0x11010;
    for(unsigned i=10;i;i--){PUSH32(g_esp,args[i-1]);}PUSH32(g_esp,0);
    CHECK(xr_recomp_try_icall(0xfe000000u+255*4)&&g_eax==0&&g_esp==sp);
    child=MEM32(0x7200);CHECK(xr_nt_wait(nt,child,&zero)==XR_NT_TIMEOUT);
    MEM32(0x7d00)=0x11024;MEM32(0x7d04)=4;MEM32(0x7d10)=0x11024;MEM32(0x7d14)=10;MEM32(0x7d20)=0x11024;MEM32(0x7d24)=7;
    for(unsigned i=0;i<3;i++){PUSH32(g_esp,0xdeadbe01);PUSH32(g_esp,0x7d00+16*i);PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+47*4)&&g_eax==0);}
    CHECK(MEM32(0x7d18)==0x7d28&&MEM32(0x7d28)==0x7d08);
    PUSH32(g_esp,0xabcdef00);PUSH32(g_esp,0x7d20);PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+47*4)&&g_eax==0&&MEM32(0x7d18)==0x7d08);
    MEM32(0x7504)=0;uint32_t shutdown_code=99;CHECK(!xr_nt_shutdown_pending(nt)&&xr_recomp_run_entry(0x11018,NULL,0,&shutdown_code)&&shutdown_code==0&&xr_nt_shutdown_pending(nt)&&MEM32(0x7500)==0&&g_esp==sp);
    CHECK(MEM32(0x7a00)==2&&MEM32(0x7a04)==0x7d10&&MEM32(0x7a08)==0x7d00);
    MEM32(0x7504)=1;CHECK(xr_recomp_run_entry(0x11018,NULL,0,&shutdown_code)&&shutdown_code==0&&MEM32(0x7500)==0&&g_esp==sp);
    uint32_t bugcode=0;CHECK(xr_recomp_run_entry(0x11020,NULL,0,&bugcode)&&bugcode==0x1234&&MEM32(0x7688)==0&&g_esp==sp);
    CHECK(xr_recomp_detach(&ctx));CHECK(xr_guest_current(OS_THREAD_SPECIFIC_10)==NULL);CHECK(!recomp_lookup_manual(0x11000));
    uint64_t canceled_marker=1;CHECK(xr_nt_wait(nt,child,&zero)==0&&xr_guest_load(m,0x7540,4,&canceled_marker)&&canceled_marker==0&&xr_nt_close(nt,child)==0);
    CHECK(xr_nt_wait_many(nt,&self,1,false,true,&zero)==0);
    CHECK(xr_nt_dereference_object(nt,m,object)==0&&xr_nt_close(nt,self)==0);
done:
    xr_icall_destroy(calls);xr_thread_guest_destroy(&other);xr_thread_guest_destroy(&t);xr_nt_destroy(nt);xr_pages_destroy(pages);
}
static void telemetry_nv_test(XrMemory *m,const char *root){
    char path[512];snprintf(path,sizeof path,"%s/xr-telemetry-contract.log",root);
    FILE *f=fopen(path,"w");CHECK(f!=NULL);if(!f)return;
    CHECK(xr_telemetry_begin(f));NV2AState *gpu=xr_nv2a_create(m);CHECK(gpu!=NULL);
    if(gpu){
        CHECK(xr_pb_init(m,gpu));CHECK(xr_nv2a_method(gpu,0,0x200,640u<<16));
        CHECK(!xr_nv2a_method(gpu,0,0x1ffc,0x1234));
        CHECK(!xr_nv2a_method(gpu,0,0x1ffc,0x5678));
        xr_pb_shutdown();xr_nv2a_destroy(gpu);
    }
    for(unsigned i=0;i<25;i++)xr_telemetry_unimpl(0x1000+i,"synthetic");
    xr_telemetry_heartbeat(0,0,0,true,true);xr_telemetry_end();fclose(f);
    CHECK(!xr_telemetry_active());
}
int main(void){WHBProcInit();if(!WHBMountSdCard()){WHBProcShutdown();return 2;}
    const char *root=WHBGetSdCardMountPath();char path[512];snprintf(path,sizeof path,"%s/xr-services-contract.txt",root);report=fopen(path,"w");
    XrMemory m={0};CHECK(xr_memory_init(&m));if(m.ram){run(&m,root);telemetry_nv_test(&m,root);xr_memory_shutdown(&m);}
    if(report){fprintf(report,"checks=%u\nfail=%u\n",checks,failed);fclose(report);}WHBUnmountSdCard();WHBProcShutdown();return failed?1:0;}
