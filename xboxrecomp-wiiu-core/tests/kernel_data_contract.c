#include "xr_kernel_data.h"
#include "xr_icall.h"
#include <whb/proc.h>
#include <whb/sdcard.h>
#include <string.h>
#include <stdatomic.h>
static FILE *report;static unsigned checks,failed;
#define CHECK(x) do{checks++;if(!(x)){failed++;if(report)fprintf(report,"FAIL %d: %s\n",__LINE__,#x);}}while(0)
static uint32_t call(XrImports *r,unsigned ord,unsigned argc,const uint32_t *a){
    XrImportFrame f={.esp=0x1000,.edx=0xabcdef};
    for(unsigned i=0;i<argc;i++)CHECK(xr_guest_store(r->memory,f.esp+4*i,4,a[i]));
    CHECK(xr_import_dispatch(r,ord,&f)&&f.esp==0x1000+4*argc&&f.edx==0xabcdef);
    return f.eax;
}
static uint64_t load(XrMemory *m,uint32_t a,unsigned n){uint64_t v=0;CHECK(xr_guest_load(m,a,n,&v));return v;}
static void string_desc(XrMemory *m,uint32_t a,uint32_t p,unsigned len,unsigned cap){
    CHECK(xr_guest_store(m,a,2,len)&&xr_guest_store(m,a+2,2,cap)&&xr_guest_store(m,a+4,4,p));
}
static void data_tests(XrMemory *m){
    uint32_t tick=xr_kernel_data_address(m,156),ver=xr_kernel_data_address(m,324),image=xr_kernel_data_address(m,326);
    CHECK(tick>=XR_KERNEL_DATA_BASE&&ver>=XR_KERNEL_DATA_BASE&&image>=XR_KERNEL_DATA_BASE);
    CHECK(xr_kernel_data_address(m,323)==0&&xr_kernel_data_address(m,16)==0&&xr_kernel_data_address(m,357)==0);
    CHECK(!xr_import_supported(156)&&!xr_import_supported(324));
    uint64_t before=load(m,tick,4);xr_sleep_ns(5000000);CHECK(load(m,tick,4)>before);
    CHECK(load(m,ver,2)==1&&load(m,ver+4,2)==5849);
    CHECK(xr_kernel_data_set_image_path(m,"D:\\contract.xbe"));
    CHECK(load(m,image,2)==15&&load(m,image+2,2)==16);
    uint32_t buf=(uint32_t)load(m,image+4,4);CHECK(!strcmp(xr_ram_span(m,buf,16),"D:\\contract.xbe"));
    CHECK(xr_pages_create(m,XR_KERNEL_DATA_BASE-4096,8192)==NULL);
    CHECK(xr_guest_store(m,0x2500,4,0x8000009c)&&xr_guest_store(m,0x2504,4,0x8000007f)&&xr_guest_store(m,0x2508,4,0x80000143));
    CHECK(!xr_thunks_bind(m,0x2500,3));CHECK(load(m,0x2500,4)==0x8000009c&&load(m,0x2504,4)==0x8000007f);
    uint8_t sample[16];memset(sample,0x5a,sizeof sample);
    CHECK(!xr_kernel_data_supply(m,323,sample,15)&&!xr_kernel_data_supply(m,16,sample,4));
    CHECK(xr_kernel_data_supply(m,323,sample,sizeof sample));
    CHECK(xr_thunks_bind(m,0x2500,3));
    CHECK(load(m,0x2500,4)==tick&&load(m,0x2504,4)==0xfe0001fc&&load(m,0x2508,4)==xr_kernel_data_address(m,323));
    CHECK(!memcmp(xr_ram_span(m,xr_kernel_data_address(m,323),16),sample,16));
}
static void page_tests(XrImports *r){
    XrMemory *m=r->memory;
    uint32_t pool=call(r,15,2,(uint32_t[]){123,0x41414141});CHECK(pool!=0);
    CHECK(call(r,23,1,(uint32_t[]){pool})==123);
    CHECK(!xr_pages_free(r->pages,pool,false));
    CHECK(call(r,17,1,(uint32_t[]){pool})==0&&call(r,23,1,(uint32_t[]){pool})==0);
    uint32_t a=call(r,166,5,(uint32_t[]){8192,0x220000,0x22ffff,16384,4});
    CHECK(a>=0x80220000&&a<=0x8022e000&&!(a&16383));
    CHECK(call(r,173,1,(uint32_t[]){a+123})==(a&0x3ffffff)+123);
    CHECK(call(r,180,1,(uint32_t[]){a+4096})==8192&&call(r,179,1,(uint32_t[]){a})==4);
    CHECK(!call(r,166,5,(uint32_t[]){8192,0x220000,0x220fff,4096,4}));
    CHECK(!call(r,166,5,(uint32_t[]){8192,0,0xffffffff,4096,2}));
    CHECK(call(r,175,3,(uint32_t[]){a+4095,2,0})==0);
    CHECK(call(r,176,2,(uint32_t[]){a&0x3ffffff,0})==0);
    CHECK(call(r,171,1,(uint32_t[]){a})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,175,3,(uint32_t[]){a+4095,2,1})==0);
    CHECK(call(r,175,3,(uint32_t[]){a,8192,1})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,171,1,(uint32_t[]){a})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,176,2,(uint32_t[]){a&0x3ffffff,1})==0);
    CHECK(call(r,176,2,(uint32_t[]){a&0x3ffffff,1})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,171,1,(uint32_t[]){a})==0&&call(r,179,1,(uint32_t[]){a})==1);
    CHECK(call(r,175,3,(uint32_t[]){a,1,0})==XR_NT_INVALID_PARAMETER);
    CHECK(xr_guest_store(m,0x4010,4,36));
    CHECK(call(r,181,1,(uint32_t[]){0x4010})==0&&load(m,0x4014,4)==16384&&load(m,0x4018,4)==512);
    uint32_t stat_pool=call(r,15,2,(uint32_t[]){4097,0});CHECK(stat_pool!=0);
    CHECK(call(r,181,1,(uint32_t[]){0x4010})==0&&load(m,0x4018,4)==510&&load(m,0x4028,4)==2);
    CHECK(call(r,17,1,(uint32_t[]){stat_pool})==0);
    CHECK(xr_guest_store(m,0x4010,4,4));CHECK(call(r,181,1,(uint32_t[]){0x4010})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,1,0,NULL)==0);CHECK(call(r,4,1,(uint32_t[]){0x4800})==0&&call(r,1,0,NULL)==0x4800);
    CHECK(call(r,4,1,(uint32_t[]){0xffffffff})==XR_NT_INVALID_PARAMETER&&call(r,1,0,NULL)==0x4800);
    CHECK(call(r,4,1,(uint32_t[]){0})==0&&call(r,1,0,NULL)==0);
    const uint8_t key[]={0x00,0xff,0x02,0x03,0xaa,0x55,0x7e,0x80};const uint8_t parity[]={0x01,0xfe,0x02,0x02,0xab,0x54,0x7f,0x80};
    CHECK(xr_memory_write(m,0x4800,key,8));CHECK(call(r,346,2,(uint32_t[]){0x4800,8})==0);
    CHECK(!memcmp(xr_ram_span(m,0x4800,8),parity,8));CHECK(call(r,346,2,(uint32_t[]){0xffffffff,1})==XR_NT_INVALID_PARAMETER);
    uint32_t top=call(r,169,2,(uint32_t[]){7000,0});CHECK(top!=0);
    CHECK(call(r,170,2,(uint32_t[]){top-4,top-8192})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,170,2,(uint32_t[]){top,top-8192})==0);
    CHECK(call(r,320,2,(uint32_t[]){0x4000,16})==0&&load(m,0x4000,8)==0);
}
static void rtl_tests(XrImports *r){
    XrMemory *m=r->memory;uint8_t cp[]={0x41,0x80,0xc9};
    CHECK(xr_memory_write(m,0x4100,cp,3));string_desc(m,0x4200,0x4100,3,3);
    CHECK(call(r,260,3,(uint32_t[]){0x4210,0x4200,1})==0&&load(m,0x4210,2)==6);
    uint32_t wide=(uint32_t)load(m,0x4214,4);
    CHECK(load(m,wide,2)==0x41&&load(m,wide+2,2)==0x20ac&&load(m,wide+4,2)==0xc9&&load(m,wide+6,2)==0);
    CHECK(call(r,290,2,(uint32_t[]){0x4220,wide})==0&&load(m,0x4220,2)==6);
    CHECK(call(r,308,3,(uint32_t[]){0x4230,0x4220,1})==0&&load(m,0x4230,2)==3);
    CHECK(!memcmp(xr_ram_span(m,(uint32_t)load(m,0x4234,4),3),cp,3));
    CHECK(call(r,286,1,(uint32_t[]){0x4230})==0&&call(r,287,1,(uint32_t[]){0x4210})==0);
    uint8_t lower[]={0x61,0x80,0xe9};CHECK(xr_memory_write(m,0x4300,lower,3));string_desc(m,0x4310,0x4300,3,3);
    CHECK(call(r,279,3,(uint32_t[]){0x4200,0x4310,0})==0&&call(r,279,3,(uint32_t[]){0x4200,0x4310,1})==1);
    CHECK(call(r,301,1,(uint32_t[]){XR_NT_ACCESS_DENIED})==5&&call(r,301,1,(uint32_t[]){XR_NT_NAME_NOT_FOUND})==2);
    uint16_t time[]={2000,2,29,23,59,58,123,0};for(unsigned i=0;i<8;i++)CHECK(xr_guest_store(m,0x4400+i*2,2,time[i]));
    CHECK(call(r,304,2,(uint32_t[]){0x4400,0x4500})==1);
    CHECK(call(r,305,2,(uint32_t[]){0x4500,0x4600})==0);
    for(unsigned i=0;i<7;i++)CHECK(load(m,0x4600+i*2,2)==time[i]);
    CHECK(load(m,0x460e,2)==2);CHECK(xr_guest_store(m,0x4400,2,1900));CHECK(call(r,304,2,(uint32_t[]){0x4400,0x4500})==0);
}
typedef struct {XrNt *nt;atomic_uint stage;} LockJob;
static int lock_worker(void *arg){
    LockJob *job=arg;atomic_store(&job->stage,1);
    if(xr_nt_critical_enter(job->nt,0x6000)!=0)return 1;
    atomic_store(&job->stage,2);
    return xr_nt_critical_leave(job->nt,0x6000)!=0;
}
static void critical_tests(XrImports *r){
    CHECK(call(r,291,1,(uint32_t[]){0x6000})==0);
    CHECK(call(r,277,1,(uint32_t[]){0x6000})==0&&call(r,277,1,(uint32_t[]){0x6000})==0);
    LockJob job={.nt=r->nt,.stage=ATOMIC_VAR_INIT(0)};
    XrThread *t=xr_thread_start(lock_worker,&job,65536,16);CHECK(t!=NULL);
    if(t){
        for(unsigned i=0;i<100&&!atomic_load(&job.stage);i++)xr_sleep_ns(1000000);
        CHECK(atomic_load(&job.stage)==1);
        CHECK(call(r,294,1,(uint32_t[]){0x6000})==0);xr_sleep_ns(3000000);
        CHECK(atomic_load(&job.stage)==1);
        CHECK(call(r,294,1,(uint32_t[]){0x6000})==0);
        int rc=-1;CHECK(xr_thread_join(&t,&rc)&&rc==0&&atomic_load(&job.stage)==2);
    }else{call(r,294,1,(uint32_t[]){0x6000});call(r,294,1,(uint32_t[]){0x6000});}
    CHECK(call(r,294,1,(uint32_t[]){0x6000})==XR_NT_INVALID_PARAMETER);
}
static void timer_tests(XrImports *r){
    uint64_t due=(uint64_t)(int64_t)-30000;int64_t timeout=-1000000,zero=0;
    CHECK(call(r,113,2,(uint32_t[]){0x6100,1})==0);
    CHECK(call(r,149,4,(uint32_t[]){0x6100,(uint32_t)due,(uint32_t)(due>>32),0})==0);
    CHECK(xr_ke_wait_for_single_object(r->nt,0x6100,&timeout)==0);
    CHECK(xr_ke_wait_for_single_object(r->nt,0x6100,&zero)==XR_NT_TIMEOUT);
    CHECK(call(r,97,1,(uint32_t[]){0x6100})==0);
    due=(uint64_t)(int64_t)-1000000;
    CHECK(call(r,149,4,(uint32_t[]){0x6100,(uint32_t)due,(uint32_t)(due>>32),0})==0);
    CHECK(call(r,97,1,(uint32_t[]){0x6100})==1);
    CHECK(call(r,149,4,(uint32_t[]){0x6100,0,0,0x1234})==XR_NT_NOT_SUPPORTED);
    CHECK(call(r,113,2,(uint32_t[]){0x6200,0})==0);
    due=(uint64_t)(int64_t)-10000;
    CHECK(call(r,150,5,(uint32_t[]){0x6200,(uint32_t)due,(uint32_t)(due>>32),2,0})==0);
    CHECK(xr_ke_wait_for_single_object(r->nt,0x6200,&timeout)==0);
    CHECK(xr_ke_wait_for_single_object(r->nt,0x6200,&zero)==0);
    CHECK(call(r,97,1,(uint32_t[]){0x6200})==1);
}
static void nt_tests(XrImports *r,const char *root){
    XrMemory *m=r->memory;char path[512];snprintf(path,sizeof path,"%s/xr-kernel-file-test.txt",root);
    XrHandle h=0;CHECK(xr_nt_create_file(r->nt,"T:\\xr-kernel-file-test.txt",XR_FILE_READ|XR_FILE_WRITE,XR_FILE_OVERWRITE_IF,&h)==0);
    if(!h)return;
    size_t done=0;CHECK(xr_nt_write_file(r->nt,h,"test1234",8,NULL,&done)==0&&done==8);
    CHECK(call(r,211,5,(uint32_t[]){h,0x5000,0x5100,24,5})==0&&load(m,0x5108,8)==8&&load(m,0x5004,4)==24);
    CHECK(xr_guest_store(m,0x5200,8,2));
    CHECK(call(r,226,5,(uint32_t[]){h,0x5000,0x5200,8,14})==0);
    CHECK(call(r,197,3,(uint32_t[]){h,0x5300,2})==0);XrHandle dup=(XrHandle)load(m,0x5300,4);
    CHECK(call(r,211,5,(uint32_t[]){dup,0x5000,0x5100,8,14})==0&&load(m,0x5100,8)==2);
    char buf[2];CHECK(xr_nt_read_file(r->nt,dup,buf,2,NULL,&done)==0&&done==2&&!memcmp(buf,"st",2));
    CHECK(call(r,211,5,(uint32_t[]){h,0x5000,0x5100,8,14})==0&&load(m,0x5100,8)==4);
    XrVolumeInfo info;uint32_t volume=xr_nt_volume_info(r->nt,h,&info);
    if(report)fprintf(report,"volume_status=%08x\n",volume);
    if(!volume)CHECK(info.available<=info.total);
    CHECK(!xr_import_supported(218)); /* virtual SD geometry still unavailable */
    CHECK(xr_nt_close(r->nt,h)==0&&xr_nt_close(r->nt,dup)==0);
    const char *guest="T:\\xr-kernel-file-test.txt";size_t len=strlen(guest);
    CHECK(xr_memory_write(m,0x5500,guest,len));string_desc(m,0x5600,0x5500,len,len);
    CHECK(xr_guest_store(m,0x5610,4,0)&&xr_guest_store(m,0x5614,4,0x5600)&&xr_guest_store(m,0x5618,4,0));
    CHECK(call(r,210,2,(uint32_t[]){0x5610,0x5700})==0&&load(m,0x5728,8)==8&&load(m,0x5720,8)==4096);
    CHECK(call(r,210,2,(uint32_t[]){0x5610,0xffffffff})==XR_NT_INVALID_PARAMETER);
    CHECK(xr_guest_store(m,0x5500,1,'D'));CHECK(call(r,195,1,(uint32_t[]){0x5610})==XR_NT_ACCESS_DENIED);
    CHECK(xr_guest_store(m,0x5500,1,'T'));CHECK(call(r,195,1,(uint32_t[]){0x5610})==0);
    CHECK(call(r,210,2,(uint32_t[]){0x5610,0x5700})==XR_NT_NAME_NOT_FOUND);
}
int main(void){
    WHBProcInit();if(!WHBMountSdCard()){WHBProcShutdown();return 2;}
    const char *root=WHBGetSdCardMountPath();char path[512];snprintf(path,sizeof path,"%s/xr-kernel-data-contract.txt",root);report=fopen(path,"w");
    XrMemory m={0};CHECK(xr_memory_init(&m));
    if(m.ram){data_tests(&m);XrGuestPages *pages=xr_pages_create(&m,0x200000,0x200000);XrMounts mounts={root,root,root,root};XrNt *nt=xr_nt_create(&mounts);
        CHECK(nt&&pages);if(nt&&pages){XrImports r={&m,nt,pages};page_tests(&r);rtl_tests(&r);critical_tests(&r);timer_tests(&r);nt_tests(&r,root);}
        xr_nt_destroy(nt);xr_pages_destroy(pages);xr_memory_shutdown(&m);}
    if(report){fprintf(report,"checks=%u\nfail=%u\n",checks,failed);fclose(report);}WHBUnmountSdCard();WHBProcShutdown();return failed?1:0;
}
