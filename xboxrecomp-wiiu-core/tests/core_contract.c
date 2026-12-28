#include "xr_cafe_platform.h"
#include <whb/proc.h>
#include <whb/sdcard.h>
#include <string.h>
static struct {uint32_t off;unsigned width;uint64_t value;unsigned writes;} reg;
static bool rd(void *ctx,uint32_t off,unsigned n,uint64_t *v){if(ctx!=&reg||off!=reg.off||n!=reg.width)return false;*v=reg.value;return true;}
static bool wr(void *ctx,uint32_t off,unsigned n,uint64_t v){if(ctx!=&reg)return false;reg.off=off;reg.width=n;reg.value=v;reg.writes++;return true;}
static OSMutex mutex;static int counter;
static int worker(void *p){xr_mutex_lock(&mutex);counter+=*(int *)p;xr_mutex_unlock(&mutex);return 17;}
int main(void){WHBProcInit();unsigned checks=0,fail=0;
#define CHECK(x) do{checks++;if(!(x))fail++;}while(0)
    XrMemory m={0};bool ready=xr_memory_init(&m);CHECK(ready);
    if(ready){uint64_t v=0;CHECK(((uintptr_t)m.ram&4095)==0);CHECK(xr_guest_load(&m,0,8,&v)&&v==0);CHECK(xr_guest_store(&m,3,8,UINT64_C(0x1122334455667788)));CHECK(xr_guest_load(&m,0x80000003,8,&v)&&v==UINT64_C(0x1122334455667788));uint8_t b[8];CHECK(xr_memory_read(&m,3,b,8)&&b[0]==0x88&&b[7]==0x11);CHECK(xr_guest_store(&m,XR_RAM_BYTES-2,4,0xaabbccdd));CHECK(xr_guest_load(&m,XR_RAM_BYTES-2,4,&v)&&v==0xaabbccdd);CHECK(xr_ram_span(&m,XR_RAM_BYTES-2,4)==NULL);CHECK(!xr_guest_load(&m,0x74000000,4,&v));CHECK(!xr_guest_load(&m,0xf3fffffe,4,&v)&&!xr_guest_load(&m,0xf4000000,1,&v)&&!xr_guest_load(&m,0xefffffff,1,&v));CHECK(!xr_guest_store(&m,XR_NV2A_BASE,4,1));xr_memory_bind(&m,(XrMmioDevice){&reg,rd,wr},(XrMmioDevice){&reg,rd,wr});CHECK(xr_guest_store(&m,XR_NV2A_BASE+0x100,4,0x12345678)&&reg.off==0x100);CHECK(xr_guest_load(&m,XR_NV2A_BASE+0x100,4,&v)&&v==0x12345678);CHECK(xr_guest_store(&m,XR_APU_BASE+4,4,0x9876)&&reg.off==4);CHECK(!xr_guest_store(&m,XR_APU_BASE+1,4,0));CHECK(!xr_guest_store(&m,0xfe880000,4,0));xr_memory_shutdown(&m);CHECK(!m.ram);}
    xr_mutex_init(&mutex);int n=5,code=0;XrThread *t=xr_thread_start(worker,&n,65536,16);CHECK(t!=NULL);if(t)CHECK(xr_thread_join(&t,&code)&&code==17&&counter==5&&!t);
    uint64_t before=xr_monotonic_ns();xr_sleep_ns(2000000);CHECK(xr_monotonic_ns()>=before+1000000);
    if(WHBMountSdCard()){char path[256];snprintf(path,sizeof path,"%s/xr-core-file.bin",WHBGetSdCardMountPath());FILE *f=xr_file_open(path,"wb+");CHECK(f!=NULL);if(f){uint8_t a[4]={1,2,3,4},b[4]={0};size_t done=0;CHECK(xr_file_write(f,a,4,&done)&&done==4);CHECK(xr_file_seek(f,0,SEEK_SET));CHECK(xr_file_read(f,b,4,&done)&&done==4&&!memcmp(a,b,4));CHECK(xr_file_close(f));}snprintf(path,sizeof path,"%s/xr-core-report.txt",WHBGetSdCardMountPath());f=fopen(path,"w");if(f){fprintf(f,"checks=%u\nfail=%u\nram_ready=%d\n",checks,fail,ready);fclose(f);}WHBUnmountSdCard();}
    WHBProcShutdown();return fail?1:0;
}
