#include "recomp_funcs.h"
#include <xr_cafe_recomp_types.h>
#include <whb/proc.h>
#include <whb/sdcard.h>

static FILE *report;static unsigned checks,fail;
#define CHECK(x) do{checks++;if(!(x)){fail++;if(report)fprintf(report,"FAIL %d: %s\n",__LINE__,#x);}}while(0)
typedef struct {XrGuestThread *thread;XrImports *imports;XrIcallTable *calls;uint32_t seed;} Job;
/* Every former native TLS name is exercised through the generated header. */
static void seed_regs(uint32_t v){
    g_eax=v;g_ecx=v+1;g_edx=v+2;g_ebx=v+3;g_ebp=v+4;g_esi=v+5;g_edi=v+6;
    g_eflags=v+7;g_seh_ebp=v+8;g_df=1;g_fp_top=3;g_fp_control_word=0x37f;g_fp_cmp=2;g_fp_cc=0x4500;g_mxcsr=v==100?0x1f80:0x5f80;
    for(unsigned i=0;i<8;i++)g_fp_stack[i]=v+i;
#define SEED(n) g_xmm##n.u[0]=v+n;g_mm##n.q=v+n
    SEED(0);SEED(1);SEED(2);SEED(3);SEED(4);SEED(5);SEED(6);SEED(7);
#undef SEED
}
static bool verify_regs(uint32_t v,bool called,uint32_t fs){
    uint32_t result=v+7;
    bool ok=g_eax==(called?result:v)&&g_ecx==(called?result:v+1)&&g_edx==(called?fs:v+2)&&g_ebx==v+3&&g_ebp==v+4&&g_esi==v+5&&g_edi==v+6&&g_eflags==v+7&&g_seh_ebp==v+8&&g_df==1&&g_fp_top==(called?2:3)&&g_fp_control_word==0x37f&&g_fp_cmp==2&&g_fp_cc==0x4500&&g_fs_base==fs&&g_mxcsr==(called?0x3f80:(v==100?0x1f80:0x5f80));
    for(unsigned i=0;i<8;i++)ok=ok&&g_fp_stack[i]==(called&&i==2?1.0:(double)(v+i));
    ok=ok&&g_xmm0.u[0]==(called?result:v)&&g_mm0.q==(called?result:v);
#define EQ(n) ok=ok&&g_xmm##n.u[0]==v+n&&g_mm##n.q==v+n
    EQ(1);EQ(2);EQ(3);EQ(4);EQ(5);EQ(6);EQ(7);
#undef EQ
    return ok;
}
static bool invoke(uint32_t v){uint32_t sp=g_esp;PUSH32(g_esp,v);PUSH32(g_esp,0x1234);return xr_recomp_try_icall(0x11000)&&g_esp==sp&&MEM32(sp-20)==(v==100?0x1f80:0x5f80)&&MEM32(sp-16)==0x3f80;}
static int worker(void *arg){Job *j=arg;CPUContext cpu={0};if(!xr_recomp_attach(&cpu,j->thread,j->imports,j->calls))return 1;
    if(g_mxcsr!=0x1f80){xr_recomp_detach(&cpu);return 3;}
    uint32_t sp=g_esp;seed_regs(j->seed);bool ok=verify_regs(j->seed,false,j->thread->fs)&&invoke(j->seed)&&verify_regs(j->seed,true,j->thread->fs)&&g_esp==sp;
    return xr_recomp_detach(&cpu)&&ok?0:2;
}
typedef struct {unsigned reads,writes;uint32_t offset,value;} Probe;
static bool bus_read(void *p,uint32_t a,unsigned n,uint64_t *v){Probe *b=p;if(a!=0x10||n!=4)return false;b->reads++;*v=0x10293847;return true;}
static bool bus_write(void *p,uint32_t a,unsigned n,uint64_t v){Probe *b=p;if(a!=0x14||n!=4)return false;b->writes++;b->offset=a;b->value=(uint32_t)v;return true;}
static void run(XrMemory *mem,const char *root){
    XrGuestPages *pages=xr_pages_create(mem,0x200000,0x200000);XrMounts mounts={root,root,root,root};XrNt *nt=xr_nt_create(&mounts);
    XrIcallTable *calls=xr_icall_create(3);XrGuestThread t={0},other={0};XrImports imports={mem,nt,pages};CPUContext cpu={0};
    CHECK(pages&&nt&&calls);if(!pages||!nt||!calls)goto done;
    CHECK(recomp_get_count()==3);CHECK(recomp_lookup(0x11000)==sub_00011000&&recomp_lookup(0x11040)==sub_00011040&&!recomp_lookup(0x11001));
    CHECK(xr_icall_add_manual(calls,0x11000,recomp_lookup(0x11000))&&xr_icall_add_manual(calls,0x11040,recomp_lookup(0x11040))&&xr_icall_add_manual(calls,0x11080,recomp_lookup(0x11080))&&xr_icall_seal(calls));
    CHECK(xr_thread_guest_init(&t,mem,pages,65536,0,0,0));CHECK(xr_thread_guest_init(&other,mem,pages,65536,0,0,0));
    bool attached=xr_recomp_attach(&cpu,&t,&imports,calls);CHECK(attached);if(!attached)goto done;
    uint32_t sp=g_esp;seed_regs(100);CHECK(verify_regs(100,false,t.fs));CHECK(invoke(100));CHECK(verify_regs(100,true,t.fs));g_mxcsr=0x7f80;
    Job job={&other,&imports,calls,500};XrThread *th=xr_thread_start(worker,&job,128*1024,16);CHECK(th!=NULL);
    if(th){int rc=-1;CHECK(xr_thread_join(&th,&rc)&&rc==0);}
    CHECK(g_mxcsr==0x7f80);g_mxcsr=0x3f80;
    CHECK(verify_regs(100,true,t.fs)&&g_esp==sp&&other.frame.eax==507&&other.fs!=t.fs);
    Probe probe={0};xr_memory_bind(mem,(XrMmioDevice){&probe,bus_read,bus_write},(XrMmioDevice){0});
    MEM_WRITE32(0x7100,0x12345678);MEM_WRITE32(0x7104,0xabcdef01);
    uint32_t args[]={0xfd000010,0x7100,0x7110},status=99;
    CHECK(xr_recomp_run_entry(0x11080,args,3,&status)&&status==0&&g_esp==sp);
    CHECK(probe.reads==1&&probe.writes==1&&probe.offset==0x14&&probe.value==0x10293847);
    CHECK(MEM_READ32(0x7110)==0x12345678&&MEM_READ32(0x7114)==0xabcdef01);
    args[0]=0;MEM_WRITE32(0x7110,0);
    CHECK(xr_recomp_run_entry(0x11080,args,3,&status)&&status==0xc0000005u&&g_esp==sp&&MEM_READ32(0x7110)==0);
    xr_memory_bind(mem,(XrMmioDevice){0},(XrMmioDevice){0});
    CHECK(xr_recomp_detach(&cpu));
done:
    xr_thread_guest_destroy(&other);xr_thread_guest_destroy(&t);xr_icall_destroy(calls);xr_nt_destroy(nt);xr_pages_destroy(pages);
}
int main(void){WHBProcInit();if(!WHBMountSdCard()){WHBProcShutdown();return 2;}
    const char *root=WHBGetSdCardMountPath();char path[512];snprintf(path,sizeof path,"%s/xr-portable-codegen.txt",root);report=fopen(path,"w");
    XrMemory m={0};CHECK(xr_memory_init(&m));if(m.ram){run(&m,root);xr_memory_shutdown(&m);}
    if(report){fprintf(report,"checks=%u\nfail=%u\n",checks,fail);fclose(report);}WHBUnmountSdCard();WHBProcShutdown();return fail?1:0;}
