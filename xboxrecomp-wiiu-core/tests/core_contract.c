#include "xr_cafe_platform.h"
#include "xr_ohci.h"
#include "xr_nvnet.h"
#include "xr_apu_mmio.h"
#include "xr_ac97.h"
#include <whb/proc.h>
#include <whb/sdcard.h>
#include <string.h>
static struct {uint32_t off;unsigned width;uint64_t value;unsigned writes;} reg;
static bool rd(void *ctx,uint32_t off,unsigned n,uint64_t *v){if(ctx!=&reg||off!=reg.off||n!=reg.width)return false;*v=reg.value;return true;}
static bool wr(void *ctx,uint32_t off,unsigned n,uint64_t v){if(ctx!=&reg)return false;reg.off=off;reg.width=n;reg.value=v;reg.writes++;return true;}
static OSMutex mutex;static int counter;
static int worker(void *p){xr_mutex_lock(&mutex);counter+=*(int *)p;xr_mutex_unlock(&mutex);return 17;}
static int pcm_reject(const int16_t *s,int n){(void)s;(void)n;return 0;}
static int pcm_frames;static int16_t pcm_first;static int pcm_submit(const int16_t *s,int n){pcm_first=s[0];pcm_frames+=n;return 1;}
int main(void){WHBProcInit();unsigned checks=0,fail=0;
#define CHECK(x) do{checks++;if(!(x))fail++;}while(0)
    XrMemory m={0};bool ready=xr_memory_init(&m);CHECK(ready);
    if(ready){uint64_t v=0;CHECK(((uintptr_t)m.ram&4095)==0);CHECK(xr_guest_load(&m,0,8,&v)&&v==0);CHECK(xr_guest_store(&m,3,8,UINT64_C(0x1122334455667788)));CHECK(xr_guest_load(&m,0x80000003,8,&v)&&v==UINT64_C(0x1122334455667788));uint8_t b[8];CHECK(xr_memory_read(&m,3,b,8)&&b[0]==0x88&&b[7]==0x11);CHECK(xr_guest_store(&m,XR_RAM_BYTES-2,4,0xaabbccdd));CHECK(xr_guest_load(&m,XR_RAM_BYTES-2,4,&v)&&v==0xaabbccdd);CHECK(xr_ram_span(&m,XR_RAM_BYTES-2,4)==NULL);CHECK(!xr_guest_load(&m,0x74000000,4,&v));CHECK(!xr_guest_load(&m,0xf3fffffe,4,&v)&&!xr_guest_load(&m,0xf4000000,1,&v)&&!xr_guest_load(&m,0xefffffff,1,&v));CHECK(!xr_guest_store(&m,XR_NV2A_BASE,4,1));xr_memory_bind(&m,(XrMmioDevice){&reg,rd,wr},(XrMmioDevice){&reg,rd,wr});CHECK(xr_guest_store(&m,XR_NV2A_BASE+0x100,4,0x12345678)&&reg.off==0x100);CHECK(xr_guest_load(&m,XR_NV2A_BASE+0x100,4,&v)&&v==0x12345678);CHECK(xr_guest_store(&m,XR_APU_BASE+4,4,0x9876)&&reg.off==4);CHECK(!xr_guest_store(&m,XR_APU_BASE+1,4,0));CHECK(!xr_guest_store(&m,0xfe880000,4,0));XrOhci *ohci=xr_ohci_create(&m);CHECK(ohci!=NULL);
        if(ohci){
            CHECK(xr_guest_load(&m,XR_OHCI0_BASE,4,&v)&&v==0x10);
            CHECK(xr_guest_load(&m,XR_OHCI1_BASE,1,&v)&&v==0x10);
            CHECK(xr_guest_load(&m,XR_OHCI0_BASE+0x48,4,&v)&&v==0x202);
            CHECK(xr_guest_load(&m,XR_OHCI0_BASE+0x54,4,&v)&&v==0x100);
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+8,4,1)&&xr_guest_load(&m,XR_OHCI0_BASE+8,4,&v)&&v==0);
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+0x18,4,0x4000)&&xr_guest_store(&m,XR_OHCI0_BASE+4,4,0x80));
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+0x10,4,0x80000004));
            xr_sleep_ns(3000000);CHECK(xr_ohci_irq_pending(&m,1)&&!xr_ohci_irq_pending(&m,9));
            CHECK(xr_guest_load(&m,XR_OHCI0_BASE+0x3c,4,&v)&&v>0);
            CHECK(xr_guest_load(&m,0x4080,2,&v)&&v>0);
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+0x14,4,4)&&!xr_ohci_irq_pending(&m,1));
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+0x0c,4,4)&&xr_guest_load(&m,XR_OHCI0_BASE+0x0c,4,&v)&&!(v&4));
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+0x54,4,0x10)&&xr_guest_load(&m,XR_OHCI0_BASE+0x54,4,&v)&&!(v&3));
            xr_ohci_destroy(ohci);CHECK(!xr_guest_load(&m,XR_OHCI0_BASE,4,&v));
        }
        XrNvNet *nic=xr_nvnet_create(&m);CHECK(nic!=NULL);
        if(nic){
            uint32_t n=XR_NIC_BASE;
            CHECK(xr_guest_store(&m,n+0x110,4,0x10064)&&xr_guest_load(&m,n+0x110,4,&v)&&v==0x10064);
            CHECK(xr_guest_store(&m,n+0x101,2,0x1234)&&xr_guest_load(&m,n+0x100,4,&v)&&v==0x123400);
            CHECK(xr_guest_store(&m,n+0x108,4,0x001f000f)&&xr_guest_load(&m,n+0x108,4,&v)&&v==0x001f000f);
            CHECK(xr_guest_store(&m,n+0x190,4,0x8021)&&xr_guest_load(&m,n+0x190,4,&v)&&!(v&0x8000));
            CHECK(xr_guest_load(&m,n+0x194,2,&v)&&v==0x7809&&!(v&0x24));
            CHECK(xr_guest_store(&m,n+0x190,4,0x8041)&&xr_guest_load(&m,n+0x180,4,&v)&&(v&1));
            CHECK(xr_guest_store(&m,n+0x180,1,1)&&xr_guest_load(&m,n+0x180,4,&v)&&!(v&1));
            CHECK(xr_guest_store(&m,n+0x194,2,0x8000)&&xr_guest_store(&m,n+0x190,4,0x8420));
            CHECK(xr_guest_store(&m,n+0x190,4,0x8020)&&xr_guest_load(&m,n+0x194,2,&v)&&!(v&0x8000));
            CHECK(xr_guest_store(&m,n+0x84,4,1)&&xr_guest_store(&m,n+0x144,4,1)&&xr_guest_load(&m,n,4,&v)&&v==8);
            CHECK(xr_guest_store(&m,n,1,8)&&xr_guest_load(&m,n,4,&v)&&v==0);
            CHECK(xr_guest_store(&m,n+0x188,4,4)&&xr_guest_load(&m,n+0x188,4,&v)&&!(v&4));
            CHECK(xr_guest_store(&m,n+0xfffb,4,0xdeadbeef)&&xr_guest_load(&m,n+0xfffb,4,&v)&&v==0xdeadbeef);
            CHECK(!xr_guest_store(&m,n+0xfffe,4,1));
            uint32_t alias=0;CHECK(xr_memory_map_mmio(&m,n,0x10000,4,&alias)&&xr_guest_load(&m,alias+0x110,4,&v)&&v==0x10064);
            CHECK(xr_memory_unmap_mmio(&m,alias,0x10000));
            xr_nvnet_destroy(nic);CHECK(!xr_guest_load(&m,n,4,&v));
        }
        xr_memory_bind_device(&m,XR_MMIO_APU,(XrMmioDevice){0});
        XrApuMmio *apu=xr_apu_mmio_create(&m);CHECK(apu!=NULL);
        if(apu){
            CHECK(xr_guest_load(&m,XR_APU_BASE+0x1100,1,&v)&&v==0x80);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1100,1,0)&&xr_guest_load(&m,XR_APU_BASE+0x1100,4,&v)&&v==0);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1324,4,0x5000)&&xr_guest_store(&m,XR_APU_BASE+0x1334,4,0xdeadbeef));
            CHECK(xr_guest_load(&m,0x5000,4,&v)&&v==0xdeadbeef);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1324,4,0xfd000000)&&!xr_guest_store(&m,XR_APU_BASE+0x1334,4,1));
            CHECK(xr_guest_load(&m,XR_APU_BASE+0x200c,4,&v));uint32_t clock=(uint32_t)v;
            xr_sleep_ns(2000000);CHECK(xr_guest_load(&m,XR_APU_BASE+0x200c,4,&v)&&(uint32_t)v-clock>0);
            CHECK(xr_guest_load(&m,XR_APU_BASE+0x20010,4,&v)&&v==0x80);
            XrApuClock c0,c1;CHECK(xr_apu_clock(apu,&c0));
            xr_sleep_ns(24000000);xr_apu_tick(apu);
            CHECK(xr_apu_clock(apu,&c1)&&c1.vp_frames>=c0.vp_frames+32&&c1.gp_periods==c1.vp_frames&&c1.ep_periods==c1.vp_frames/8);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x3fffc,4,3)&&xr_guest_store(&m,XR_APU_BASE+0x5fffc,4,1));
            CHECK(xr_apu_clock(apu,&c1)&&c1.gp_reset==3&&c1.ep_reset==1);
            /* GP scratch SGE pages need not be physically consecutive. */
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x2040,4,0xa000)&&xr_guest_store(&m,XR_APU_BASE+0x20d4,4,1));
            CHECK(xr_guest_store(&m,0xa000,4,0xb000)&&xr_guest_store(&m,0xa008,4,0xd000));
            CHECK(xr_guest_store(&m,0xb800,4,0)&&xr_guest_store(&m,0xb808,4,0xffc)&&xr_guest_store(&m,0xb80c,4,2));
            CHECK(xr_guest_store(&m,0xbffc,4,0x12abcdef)&&xr_guest_store(&m,0xd000,4,0xabcdef12)&&xr_guest_store(&m,0xb810,4,3));
            xr_apu_tick(apu);
            CHECK(xr_guest_load(&m,0xb810,4,&v)&&v==0);
            CHECK(xr_guest_load(&m,XR_APU_BASE+0x30200,4,&v)&&v==0xabcdef);
            CHECK(xr_guest_load(&m,XR_APU_BASE+0x30204,4,&v)&&v==0xcdef12);
            CHECK(xr_apu_clock(apu,&c1)&&c1.gp_commands==1);
            CHECK(xr_guest_store(&m,0xb810,4,7));xr_apu_tick(apu);
            CHECK(xr_guest_load(&m,0xb810,4,&v)&&v==7);
            CHECK(xr_guest_store(&m,0xb810,4,2)&&xr_guest_store(&m,0xb80c,4,4097));xr_apu_tick(apu);
            CHECK(xr_guest_load(&m,0xb810,4,&v)&&v==2);
            CHECK(xr_guest_store(&m,0xb810,4,0));

            CHECK(xr_guest_load(&m,XR_APU_BASE+0x20010,4,&v)&&v==0x80);

            bool stable=true;for(unsigned k=0;k<257;k++)if(!xr_guest_load(&m,XR_APU_BASE+0x20010,4,&v)||v!=0x80)stable=false;
            CHECK(stable);
            CHECK(!xr_guest_store(&m,XR_APU_BASE+0x20304,4,1));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x202a4,4,0xfff)&&xr_guest_load(&m,XR_APU_BASE+0x202a4,4,&v)&&v==0xfff);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x2030,4,0x6000)&&xr_guest_store(&m,XR_APU_BASE+0x20804,4,2));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20808,4,0x12345)&&xr_guest_load(&m,0x6010,4,&v)&&v==0x12000);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20804,4,0xffffffff)&&!xr_guest_store(&m,XR_APU_BASE+0x20808,4,0x12345));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x202c,4,0x7000)&&xr_guest_store(&m,XR_APU_BASE+0x202f8,4,1));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20304,4,0x12345678)&&xr_guest_load(&m,0x7084,4,&v)&&v==0x12345678);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20350,4,0)&&xr_guest_load(&m,XR_APU_BASE+0x20350,4,&v)&&v==0);
            CHECK(!xr_guest_store(&m,XR_APU_BASE+0x20350,4,1));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20370,4,0)&&xr_guest_load(&m,XR_APU_BASE+0x20370,4,&v)&&v==0);
            CHECK(!xr_guest_store(&m,XR_APU_BASE+0x20370,4,1));
            CHECK(!xr_guest_store(&m,XR_APU_BASE+0x20124,4,0));
            CHECK(!xr_guest_store(&m,XR_APU_BASE+0x20124,4,0xffff)); /* invalid handle */
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20120,4,0x10000)&&xr_guest_store(&m,0x70d8,4,0x12345678));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20124,4,0x22000001));
            CHECK(xr_guest_load(&m,XR_APU_BASE+0x2054,4,&v)&&v==1);
            CHECK(xr_guest_load(&m,0x70fc,4,&v)&&(v&0xffff)==0xffff);
            CHECK(xr_guest_load(&m,0x70d4,4,&v)&&(v&0xFF200000)==0x22200000);
            CHECK(xr_guest_load(&m,0x70d8,4,&v)&&v==0x12000000);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20140,4,0x40001)&&xr_guest_load(&m,0x70d4,4,&v)&&(v&0x40000));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20140,4,1)&&xr_guest_load(&m,0x70d4,4,&v)&&!(v&0x40000));
            CHECK(!xr_guest_store(&m,XR_APU_BASE+0x20140,4,0xffff));
            /* Actual S16 stereo stream DMA; success must follow sink acceptance. */
            CHECK(xr_guest_store(&m,0x7084,4,0x59810000));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x2034,4,0x9000));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x115c,4,0x9800));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1004,4,0x61));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20320,4,1));
            CHECK(xr_guest_store(&m,0x9000,4,0xe000)&&xr_guest_store(&m,0x9004,4,0x00850020));
            for(unsigned j=0;j<32;j++)CHECK(xr_guest_store(&m,0xe000+j*4,4,0x10001000));
            CHECK(xr_guest_store(&m,0x986e,2,0x8000));
            xr_apu_stream_set_sink(apu,pcm_reject);CHECK(xr_apu_stream_step(apu)==0);
            CHECK(xr_guest_load(&m,0x986e,2,&v)&&v==0x8000&&!xr_apu_irq_pending(&m));
            xr_apu_stream_set_sink(apu,pcm_submit);CHECK(xr_apu_stream_step(apu)==32&&pcm_frames==32&&pcm_first==0x1000);
            CHECK(xr_guest_load(&m,0x986e,2,&v)&&v==0x0101&&xr_apu_irq_pending(&m));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x61)&&!xr_apu_irq_pending(&m));
            CHECK(xr_apu_stream_step(apu)==0);pcm_frames=0;pcm_first=0;
            xr_apu_mmio_destroy(apu);CHECK(!xr_guest_load(&m,XR_APU_BASE+0x1100,1,&v));
        }
        XrAc97 *ac=xr_ac97_create(&m,pcm_submit);CHECK(ac!=NULL);
        if(ac){
            uint32_t a=XR_AC97_BASE;
            CHECK(xr_guest_load(&m,a+0x130,4,&v)&&v==0x300);
            CHECK(xr_guest_store(&m,a+0x12c,4,6)&&xr_guest_load(&m,a+0x12c,4,&v)&&v==2);
            CHECK(xr_guest_load(&m,a+0x134,1,&v)&&v==0);
            CHECK(xr_guest_load(&m,a+0x2c,2,&v)&&v==48000&&xr_guest_load(&m,a+0x32,2,&v)&&v==48000);
            CHECK(xr_guest_store(&m,a+2,2,0x1234)&&xr_guest_store(&m,a+3,1,0x45)&&xr_guest_load(&m,a+2,2,&v)&&v==0x4534);
            CHECK(xr_guest_load(&m,a+0x7c,4,&v)&&v==0x53704144);
            CHECK(xr_guest_store(&m,0x8000,4,0x9000)&&xr_guest_store(&m,0x8004,4,0x80000004));
            CHECK(xr_guest_store(&m,0x8008,4,0x9008)&&xr_guest_store(&m,0x800c,4,4)&&xr_guest_store(&m,0x9000,4,0x43211234));
            CHECK(xr_guest_store(&m,a+0x110,4,0x8000)&&xr_guest_store(&m,a+0x115,1,1)&&xr_guest_store(&m,a+0x11b,1,0x11));
            xr_ac97_step(ac,1);CHECK(pcm_frames==1&&pcm_first==0x1234&&xr_guest_load(&m,a+0x118,2,&v)&&v==2);
            xr_ac97_step(ac,3);CHECK(pcm_frames==4&&xr_guest_load(&m,a+0x114,1,&v)&&v==1);
            CHECK(xr_guest_load(&m,a+0x116,2,&v)&&(v&15)==15);
            CHECK(xr_guest_store(&m,a+0x116,1,12)&&xr_guest_load(&m,a+0x116,2,&v)&&(v&12)==0);
            CHECK(xr_guest_store(&m,a+0x11b,1,2)&&xr_guest_load(&m,a+0x114,1,&v)&&!v);
            CHECK(xr_guest_store(&m,a+0x110,4,0xffffff00)&&xr_guest_store(&m,a+0x11b,1,1));xr_ac97_step(ac,1);
            CHECK(xr_guest_load(&m,a+0x116,2,&v)&&(v&17)==17);
            CHECK(xr_guest_store(&m,a+0x170,4,0x8000)&&xr_guest_load(&m,a+0x140,4,&v)&&v==0x8000);
            CHECK(xr_guest_store(&m,a+0x17c,4,0x02000000)&&xr_guest_load(&m,a+0x17c,4,&v)&&v==0x02000000);
            CHECK(xr_guest_store(&m,a+0x17b,1,0x11)&&!xr_ac97_irq_pending(&m));
            xr_ac97_step(ac,2);CHECK(xr_ac97_irq_pending(&m)&&xr_guest_load(&m,a+0x176,2,&v)&&(v&8));
            CHECK(xr_guest_load(&m,a+0x130,4,&v)&&(v&0x10));
            CHECK(xr_guest_store(&m,a+0x176,1,12)&&!xr_ac97_irq_pending(&m));
            xr_ac97_destroy(ac);CHECK(!xr_guest_load(&m,a+0x130,4,&v));
        }
        xr_memory_shutdown(&m);CHECK(!m.ram);}
    xr_mutex_init(&mutex);int n=5,code=0;XrThread *t=xr_thread_start(worker,&n,65536,16);CHECK(t!=NULL);if(t)CHECK(xr_thread_join(&t,&code)&&code==17&&counter==5&&!t);
    uint64_t before=xr_monotonic_ns();xr_sleep_ns(2000000);CHECK(xr_monotonic_ns()>=before+1000000);
    if(WHBMountSdCard()){char path[256];snprintf(path,sizeof path,"%s/xr-core-file.bin",WHBGetSdCardMountPath());FILE *f=xr_file_open(path,"wb+");CHECK(f!=NULL);if(f){uint8_t a[4]={1,2,3,4},b[4]={0};size_t done=0;CHECK(xr_file_write(f,a,4,&done)&&done==4);CHECK(xr_file_seek(f,0,SEEK_SET));CHECK(xr_file_read(f,b,4,&done)&&done==4&&!memcmp(a,b,4));CHECK(xr_file_close(f));}snprintf(path,sizeof path,"%s/xr-core-report.txt",WHBGetSdCardMountPath());f=fopen(path,"w");if(f){fprintf(f,"checks=%u\nfail=%u\nram_ready=%d\n",checks,fail,ready);fclose(f);}WHBUnmountSdCard();}
    WHBProcShutdown();return fail?1:0;
}
