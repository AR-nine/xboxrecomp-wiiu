#include "xr_nt.h"
#include "xr_cafe_platform.h"
#include "xr_nt_guest.h"
#include <coreinit/event.h>
#include <whb/proc.h>
#include <whb/sdcard.h>
#include <string.h>
#include <unistd.h>

static unsigned checks,fail;
#define CHECK(x) do { checks++; if(!(x)){fail++; if(report)fprintf(report,"FAIL line %d: %s\n",__LINE__,#x);} } while(0)
static FILE *report;
typedef struct { XrNt *nt; XrHandle h; OSEvent ready; XrNtStatus result; } Job;
static int waiter(void *arg){Job *j=arg;int64_t timeout=-5000000;OSSignalEvent(&j->ready);j->result=xr_nt_wait(j->nt,j->h,&timeout);return 0;}
int main(void){
    WHBProcInit();if(!WHBMountSdCard()){WHBProcShutdown();return 2;}
    const char *root=WHBGetSdCardMountPath();char path[1024];snprintf(path,sizeof path,"%s/xr-nt-report.txt",root);report=fopen(path,"w");
    XrMounts m={root,root,root,root};XrNt *nt=xr_nt_create(&m);CHECK(nt!=NULL);if(!nt)goto finish;
    char expected[1024];snprintf(expected,sizeof expected,"%s/a/b.bin",root);
    CHECK(xr_nt_path(nt,"D:\\a\\b.bin",path,sizeof path,false)==XR_NT_OK&&!strcmp(path,expected));
    CHECK(xr_nt_path(nt,"\\??\\U:\\a/b.bin",path,sizeof path,true)==XR_NT_OK&&!strcmp(path,expected));
    CHECK(xr_nt_path(nt,"\\Device\\CdRom0\\a\\b.bin",path,sizeof path,false)==XR_NT_OK&&!strcmp(path,expected));
    CHECK(xr_nt_path(nt,"D:\\a",path,sizeof path,true)==XR_NT_ACCESS_DENIED);
    CHECK(xr_nt_path(nt,"T:\\..\\evil",path,sizeof path,true)==XR_NT_ACCESS_DENIED);
    CHECK(xr_nt_path(nt,"U:\\.. \\evil",path,sizeof path,true)==XR_NT_ACCESS_DENIED);
    CHECK(xr_nt_path(nt,"X:\\x",path,sizeof path,false)==XR_NT_INVALID_PARAMETER);
    CHECK(xr_nt_path(nt,"T:\\a",path,2,false)==XR_NT_INVALID_PARAMETER);
    XrNt *app=xr_nt_create_app_mounts("sd:/wiiu/apps/xr_contract_fixture");CHECK(app!=NULL);
    if(app){CHECK(xr_nt_path(app,"D:\\a.bin",path,sizeof path,false)==XR_NT_OK&&!strcmp(path,"sd:/wiiu/apps/xr_contract_fixture/game/a.bin"));CHECK(xr_nt_path(app,"Z:\\cache",path,sizeof path,true)==XR_NT_OK&&!strcmp(path,"sd:/wiiu/apps/xr_contract_fixture/Z/cache"));xr_nt_destroy(app);}
    int64_t poll=0,short_wait=-20000,absolute=1;XrHandle h=0,old;bool prev;
    CHECK(xr_nt_create_event(nt,false,false,&h)==XR_NT_OK);old=h;
    CHECK(xr_nt_wait(nt,h,&poll)==XR_NT_TIMEOUT);
    uint64_t before=xr_monotonic_ns();CHECK(xr_nt_wait(nt,h,&short_wait)==XR_NT_TIMEOUT);CHECK(xr_monotonic_ns()>=before+1000000);
    CHECK(xr_nt_wait(nt,h,&absolute)==XR_NT_NOT_SUPPORTED);
    CHECK(xr_nt_set_event(nt,h,&prev)==XR_NT_OK&&!prev);CHECK(xr_nt_set_event(nt,h,&prev)==XR_NT_OK&&prev);
    CHECK(xr_nt_wait(nt,h,&poll)==XR_NT_OK);CHECK(xr_nt_wait(nt,h,&poll)==XR_NT_TIMEOUT);
    CHECK(xr_nt_close(nt,h)==XR_NT_OK);CHECK(xr_nt_close(nt,h)==XR_NT_INVALID_HANDLE);
    CHECK(xr_nt_create_event(nt,true,false,&h)==XR_NT_OK&&h!=old);CHECK(xr_nt_wait(nt,old,&poll)==XR_NT_INVALID_HANDLE);
    Job jobs[2]={{.nt=nt,.h=h},{.nt=nt,.h=h}};XrThread *threads[2]={0};
    for(unsigned i=0;i<2;i++){OSInitEvent(&jobs[i].ready,false,OS_EVENT_MODE_MANUAL);threads[i]=xr_thread_start(waiter,&jobs[i],65536,16);CHECK(threads[i]!=NULL);if(threads[i])OSWaitEvent(&jobs[i].ready);}
    CHECK(xr_nt_set_event(nt,h,&prev)==XR_NT_OK&&!prev);
    for(unsigned i=0;i<2;i++)if(threads[i]){CHECK(xr_thread_join(&threads[i],NULL));CHECK(jobs[i].result==XR_NT_OK);}
    CHECK(xr_nt_wait(nt,h,&poll)==XR_NT_OK);CHECK(xr_nt_wait(nt,h,&poll)==XR_NT_OK);
    CHECK(xr_nt_reset_event(nt,h,&prev)==XR_NT_OK&&prev);CHECK(xr_nt_wait(nt,h,&poll)==XR_NT_TIMEOUT);CHECK(xr_nt_close(nt,h)==XR_NT_OK);
    CHECK(xr_ke_initialize_event(nt,0x1000,true,false)==XR_NT_OK);
    CHECK(xr_ke_initialize_event(nt,0x1000,true,false)==XR_NT_NAME_COLLISION);
    CHECK(xr_ke_set_event(nt,0x1000,&prev)==XR_NT_OK&&!prev);CHECK(xr_ke_wait_for_single_object(nt,0x1000,&poll)==XR_NT_OK);
    CHECK(xr_ke_reset_event(nt,0x1000,&prev)==XR_NT_OK&&prev);CHECK(xr_ke_wait_for_single_object(nt,0x1000,&poll)==XR_NT_TIMEOUT);
    CHECK(xr_ke_remove_event(nt,0x1000)==XR_NT_OK);CHECK(xr_ke_wait_for_single_object(nt,0x1000,&poll)==XR_NT_INVALID_HANDLE);
    snprintf(path,sizeof path,"%s/xr-nt-ahead.rws",root);
    FILE *ar=fopen(path,"wb");CHECK(ar!=NULL);
    if(ar){
        for(int i=0;i<8192;i++)fputc(i&255,ar);
        fclose(ar);
        CHECK(xr_nt_create_file(nt,"D:\\xr-nt-ahead.rws",XR_FILE_READ,XR_FILE_OPEN,&h)==XR_NT_OK);
        unsigned char chunk[1024];size_t got;int64_t seek=9;
        CHECK(xr_nt_read_file(nt,h,chunk,17,NULL,&got)==XR_NT_OK&&got==17);
        CHECK(xr_nt_read_file(nt,h,chunk,sizeof chunk,NULL,&got)==XR_NT_OK&&got==1024&&chunk[0]==17&&chunk[1023]==16);
        CHECK(xr_nt_read_file(nt,h,chunk,9,&seek,&got)==XR_NT_OK&&chunk[0]==9);
        CHECK(xr_nt_close(nt,h)==XR_NT_OK);
        unlink(path);
    }
    snprintf(path,sizeof path,"%s/xr-nt-test.bin",root);unlink(path);
    CHECK(xr_nt_create_file(nt,"T:\\xr-nt-test.bin",XR_FILE_READ,XR_FILE_OPEN,&h)==XR_NT_NAME_NOT_FOUND);
    CHECK(xr_nt_create_file(nt,"T:\\xr-nt-test.bin",XR_FILE_READ|XR_FILE_WRITE,XR_FILE_CREATE,&h)==XR_NT_OK);
    XrHandle other;CHECK(xr_nt_create_file(nt,"Z:\\xr-nt-test.bin",XR_FILE_WRITE,XR_FILE_CREATE,&other)==XR_NT_NAME_COLLISION);
    unsigned char a[]={7,6,5,4},b[4]={0};size_t size=0;int64_t off=0;
    CHECK(xr_nt_write_file(nt,h,a,sizeof a,NULL,&size)==XR_NT_OK&&size==4);
    CHECK(xr_nt_flush_file(nt,h)==XR_NT_OK);
    CHECK(xr_nt_read_file(nt,h,b,sizeof b,&off,&size)==XR_NT_OK&&size==4&&!memcmp(a,b,4));
    CHECK(xr_nt_read_file(nt,h,b,1,NULL,&size)==XR_NT_EOF&&size==0);
    CHECK(xr_nt_wait(nt,h,&poll)==XR_NT_INVALID_HANDLE);CHECK(xr_nt_close(nt,h)==XR_NT_OK);
    CHECK(xr_nt_create_file(nt,"D:\\xr-nt-test.bin",XR_FILE_READ,XR_FILE_OPEN,&h)==XR_NT_OK);
    CHECK(xr_nt_write_file(nt,h,a,4,NULL,&size)==XR_NT_ACCESS_DENIED);CHECK(xr_nt_close(nt,h)==XR_NT_OK);
    CHECK(xr_nt_create_file(nt,"D:\\xr-nt-test.bin",XR_FILE_WRITE,XR_FILE_OPEN,&h)==XR_NT_ACCESS_DENIED);
    {
        char dest[1024];snprintf(dest,sizeof dest,"%s/xr-atomic.bin",root);
        unlink(dest);
        for(unsigned i=1;i<=12;i++){
            XrHandle slot;
            uint32_t info=0;
            XrNtStatus rc=xr_nt_create_file_shared_ex(nt,"U:\\xr-atomic.bin",XR_FILE_WRITE,i==1?XR_FILE_OPEN_IF:XR_FILE_OVERWRITE_IF,0,&slot,&info);
            CHECK(info==(i==1?XR_FILE_CREATED:XR_FILE_OVERWRITTEN));
            CHECK(rc==XR_NT_OK);
            if(rc)break;
            CHECK(xr_nt_write_file(nt,slot,&i,sizeof i,NULL,&size)==XR_NT_OK&&size==sizeof i);
            if(i>1){
                FILE *old=fopen(dest,"rb");unsigned last=0;
                CHECK(old&&fread(&last,sizeof last,1,old)==1&&last==i-1);
                if(old)fclose(old);
            }
            CHECK(xr_nt_close(nt,slot)==XR_NT_OK);
        }
        XrNt *lost=xr_nt_create(&m);CHECK(lost);
        if(lost){
            XrHandle dirty;
            CHECK(xr_nt_create_file_shared(lost,"U:\\xr-atomic.bin",XR_FILE_WRITE,XR_FILE_OVERWRITE_IF,0,&dirty)==XR_NT_OK);
            CHECK(xr_nt_write_file(lost,dirty,"!",1,NULL,&size)==XR_NT_OK);
            xr_nt_destroy(lost);
            FILE *old=fopen(dest,"rb");unsigned last=0;
            CHECK(old&&fread(&last,sizeof last,1,old)==1&&last==12);
            if(old)fclose(old);
        }
        unlink(dest);
    }
    XrMemory mem={0};CHECK(xr_memory_init(&mem));if(mem.ram){
        const char name[]="D:\\xr-nt-test.bin";uint64_t val=0;
        CHECK(xr_memory_write(&mem,0x200,name,sizeof name-1));
        CHECK(xr_guest_store(&mem,0x100,4,0)&&xr_guest_store(&mem,0x104,4,0x120)&&xr_guest_store(&mem,0x108,4,0));
        CHECK(xr_guest_store(&mem,0x120,2,sizeof name-1)&&xr_guest_store(&mem,0x122,2,sizeof name)&&xr_guest_store(&mem,0x124,4,0x200));
        CHECK(xr_nt_guest_open(nt,&mem,0x140,0x100,0x150,XR_FILE_READ,XR_FILE_OPEN)==XR_NT_OK);
        CHECK(xr_guest_load(&mem,0x140,4,&val));h=(XrHandle)val;
        CHECK(xr_nt_guest_transfer(nt,&mem,h,0x150,0x300,4,0,false)==XR_NT_OK);
        CHECK(xr_guest_load(&mem,0x154,4,&val)&&val==4);memset(b,0,4);CHECK(xr_memory_read(&mem,0x300,b,4)&&!memcmp(a,b,4));
        CHECK(xr_nt_guest_transfer(nt,&mem,h,0x150,XR_NV2A_BASE,4,0,false)==XR_NT_INVALID_PARAMETER);
        CHECK(xr_nt_close(nt,h)==XR_NT_OK);CHECK(xr_nt_guest_open(nt,&mem,0x140,0x100,0x150,XR_FILE_READ,XR_FILE_CREATE)==XR_NT_ACCESS_DENIED);
        CHECK(xr_nt_create_event(nt,false,true,&h)==XR_NT_OK);CHECK(xr_guest_store(&mem,0x400,8,0));
        CHECK(xr_nt_guest_wait(nt,&mem,h,false,0x400)==XR_NT_OK);CHECK(xr_nt_guest_wait(nt,&mem,h,false,0x400)==XR_NT_TIMEOUT);CHECK(xr_nt_close(nt,h)==XR_NT_OK);
        xr_memory_shutdown(&mem);
    }
    unlink(path);xr_nt_destroy(nt);
finish:
    if(report){fprintf(report,"checks=%u\nfail=%u\n",checks,fail);fclose(report);}WHBUnmountSdCard();WHBProcShutdown();return fail?1:0;
}
