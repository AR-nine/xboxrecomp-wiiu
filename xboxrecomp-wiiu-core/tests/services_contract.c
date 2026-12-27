#include "recomp_types.h"
#include <coreinit/time.h>
#include <whb/proc.h>
#include <whb/sdcard.h>

static FILE *report;static unsigned checks,failed;
#define CHECK(x) do{checks++;if(!(x)){failed++;if(report)fprintf(report,"FAIL %d: %s\n",__LINE__,#x);}}while(0)
static void set_regs(uint32_t v){
    g_eax=v;g_ecx=v+1;g_edx=v+2;g_ebx=v+3;g_ebp=v+4;g_esi=v+5;g_edi=v+6;
    g_eflags=v+7;g_seh_ebp=v+8;g_df=1;g_fp_top=3;g_fp_control_word=0x37f;g_fp_cmp=2;g_fp_cc=0x4500;
    for(unsigned i=0;i<8;i++)g_fp_stack[i]=v+i;
#define SET(n) g_xmm##n.u[0]=v+n;g_mm##n.q=v+n
    SET(0);SET(1);SET(2);SET(3);SET(4);SET(5);SET(6);SET(7);
#undef SET
}
static bool regs_equal(uint32_t v){
    bool ok=g_eax==v&&g_ecx==v+1&&g_edx==v+2&&g_ebx==v+3&&g_ebp==v+4&&g_esi==v+5&&g_edi==v+6&&g_eflags==v+7&&g_seh_ebp==v+8&&g_df==1&&g_fp_top==3&&g_fp_control_word==0x37f&&g_fp_cmp==2&&g_fp_cc==0x4500;
    for(unsigned i=0;i<8;i++)ok=ok&&g_fp_stack[i]==v+i;
#define EQ(n) ok=ok&&g_xmm##n.u[0]==v+n&&g_mm##n.q==v+n
    EQ(0);EQ(1);EQ(2);EQ(3);EQ(4);EQ(5);EQ(6);EQ(7);
#undef EQ
    return ok;
}
typedef struct {XrGuestThread *thread;XrImports *imports;} Job;
static int worker(void *p){Job *j=p;CPUContext ctx={0};if(!xr_recomp_attach(&ctx,j->thread,j->imports,NULL))return 1;
    uint32_t sp=g_esp;set_regs(500);PUSH32(g_esp,0xabcdef01);xbox_SpinWait(0);bool ok=regs_equal(500)&&g_fs_base==j->thread->fs&&g_esp==sp-4&&MEM32(g_esp)==0xabcdef01;
    g_esp=sp;return xr_recomp_detach(&ctx)&&ok?0:2;}
static void manual_a(void){g_eax=MEM32(g_esp+4)+1;g_esp+=8;}
static void manual_b(void){g_eax=42;g_esp+=4;}
typedef struct {uint32_t port,width,value,reads,writes;} Port;
static bool read_port(void *p,uint32_t a,unsigned n,uint64_t *v){Port *s=p;if(a!=0xcfc)return false;s->port=a;s->width=n;s->reads++;*v=s->value;return true;}
static bool write_port(void *p,uint32_t a,unsigned n,uint64_t v){Port *s=p;if(a!=0xcf8)return false;s->port=a;s->width=n;s->writes++;s->value=(uint32_t)v;return true;}
static void run(XrMemory *m,const char *root){
    XrGuestPages *pages=xr_pages_create(m,0x200000,0x200000);XrMounts mounts={root,root,root,root};XrNt *nt=xr_nt_create(&mounts);
    XrGuestThread t={0},other={0};CPUContext ctx={0};XrImports imports={m,nt,pages};XrIcallTable *calls=xr_icall_create(2);
    CHECK(pages&&nt&&calls);if(!pages||!nt||!calls)goto done;
    CHECK(xr_thread_guest_init(&t,m,pages,65536,0,0,0));CHECK(xr_thread_guest_init(&other,m,pages,65536,0,0,0));
    CHECK(xr_icall_add_manual(calls,0x11000,manual_a));CHECK(xr_icall_add_manual(calls,0x11004,manual_b));
    CHECK(!xr_icall_lookup_manual(calls,0x11000));CHECK(xr_icall_seal(calls));
    bool attached=xr_recomp_attach(&ctx,&t,&imports,calls);CHECK(attached);if(!attached)goto done;
    uint32_t sp=g_esp;set_regs(100);CHECK(regs_equal(100)&&g_fs_base==t.fs);
    Job job={&other,&imports};XrThread *th=xr_thread_start(worker,&job,128*1024,16);CHECK(th!=NULL);
    if(th){int rc=-1;CHECK(xr_thread_join(&th,&rc)&&rc==0);}
    CHECK(regs_equal(100)&&g_esp==sp&&g_fs_base==t.fs&&other.frame.eax==500);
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
    xr_memory_bind_ports(m,(XrPortBus){0});CHECK(xbox_PortIn(0xcfc,1)==0xff);
    MEM16(0x1000)=5;MEM16(0x1002)=6;MEM32(0x1004)=0x1010;memcpy(XBOX_PTR_BYTES(0x1010,5),"hello",5);
    char buf[256];unsigned prev=xr_recomp_last_diagnostic(buf,sizeof buf);recomp_debug_service(1,0x1000);CHECK(xr_recomp_last_diagnostic(buf,sizeof buf)==prev+1&&strstr(buf,"hello"));
    recomp_debug_service(1,0);CHECK(xr_recomp_last_diagnostic(buf,sizeof buf)==prev+2&&strstr(buf,"invalid"));
    recomp_unimpl("test instruction",0x1234);CHECK(xr_recomp_last_diagnostic(buf,sizeof buf)==prev+3&&strstr(buf,"test instruction"));
    CHECK(xr_recomp_detach(&ctx));CHECK(!recomp_lookup_manual(0x11000));
done:
    xr_icall_destroy(calls);xr_thread_guest_destroy(&other);xr_thread_guest_destroy(&t);xr_nt_destroy(nt);xr_pages_destroy(pages);
}
int main(void){WHBProcInit();if(!WHBMountSdCard()){WHBProcShutdown();return 2;}
    const char *root=WHBGetSdCardMountPath();char path[512];snprintf(path,sizeof path,"%s/xr-services-contract.txt",root);report=fopen(path,"w");
    XrMemory m={0};CHECK(xr_memory_init(&m));if(m.ram){run(&m,root);xr_memory_shutdown(&m);}
    if(report){fprintf(report,"checks=%u\nfail=%u\n",checks,failed);fclose(report);}WHBUnmountSdCard();WHBProcShutdown();return failed?1:0;}
