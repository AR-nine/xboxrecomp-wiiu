#include "../src/xr_lan.h"
#include "xr_cafe_platform.h"
#include "xr_ram_scalar.h"
#include "xr_ohci.h"
#include "xr_nvnet.h"
#include "xr_apu_mmio.h"
#include "xr_apu_port.h"
#include "xr_ac97.h"
#include <whb/proc.h>
#include <whb/sdcard.h>
#include <string.h>
static struct {uint32_t off;unsigned width;uint64_t value;unsigned writes;} reg;
static bool rd(void *ctx,uint32_t off,unsigned n,uint64_t *v){if(ctx!=&reg||off!=reg.off||n!=reg.width)return false;*v=reg.value;return true;}
static bool wr(void *ctx,uint32_t off,unsigned n,uint64_t v){if(ctx!=&reg)return false;reg.off=off;reg.width=n;reg.value=v;reg.writes++;return true;}
static OSMutex mutex;static int counter;
static int worker(void *p){xr_mutex_lock(&mutex);counter+=*(int *)p;xr_mutex_unlock(&mutex);return 17;}
static uint32_t source_id;
static uint32_t active_source(void){return source_id;}
static int pcm_reject(const int16_t *s,int n){(void)s;(void)n;return 0;}
static int16_t pcm_pair[4];static int pcm_frames;static int16_t pcm_first;static int pcm_submit(const int16_t *s,int n){if(n>=2)memcpy(pcm_pair,s,sizeof pcm_pair);pcm_first=s[0];pcm_frames+=n;return 1;}
static int16_t pcm_block[64];
static int pcm_capture(const int16_t *s,int n){
    if(n!=32)return 0;
    memcpy(pcm_block,s,sizeof pcm_block);
    return 1;
}
static unsigned xid_reports,motor_port,motor_left,motor_right;
void hal_input_xid_rumble(unsigned port,uint16_t l,uint16_t r){
    motor_port=port;motor_left=l;motor_right=r;
}
static bool xid_test_input(void *ctx,uint8_t report[20]){
    (void)ctx;memset(report,0,20);report[1]=20;report[2]=0x10;report[4]=255;
    report[12]=0x34;report[13]=0x12;xid_reports++;return true;
}
static bool words(XrMemory *m,uint32_t addr,const uint32_t *p,unsigned n){
    for(unsigned i=0;i<n;i++)if(!xr_guest_store(m,addr+i*4,4,p[i]))return false;
    return true;
}
static bool control_hc(XrMemory *m,XrOhci *o,uint32_t base,unsigned address,const uint8_t setup[8],unsigned length){
    uint32_t td=0x5100,tail=0x5190,ed=0x5000;
    uint32_t e[]={address|(8u<<16),tail,td,0};
    uint32_t t[]={0xf2000000,0x6000,td+16,0x6007};
    if(!xr_memory_ram_write(m,0x6000,setup,8)||!words(m,ed,e,4)||!words(m,td,t,4))return false;
    td+=16;
    for(unsigned i=0;i<length;i+=8){
        unsigned n=length-i>8?8:length-i;
        uint32_t data[]={0xf3140000,0x6020+i,td+16,0x6020+i+n-1};
        if(!words(m,td,data,4))return false;
        td+=16;
    }
    uint32_t status[]={length?0xf2080000:0xf3100000,0,tail,0};
    if(!words(m,td,status,4)||!xr_guest_store(m,base+0x20,4,ed)||
       !xr_guest_store(m,base+8,4,2))return false;
    xr_sleep_ns(2000000);xr_ohci_tick(o);
    uint64_t v=0;if(!xr_guest_load(m,ed+8,4,&v)||(v&~2u)!=tail||
       !xr_guest_load(m,0x4084,4,&v)||v!=td||!xr_guest_load(m,td,4,&v)||(v>>28)!=0)return false;
    return xr_guest_store(m,base+0xc,4,2)&&xr_guest_load(m,0x4084,4,&v)&&v==0;
}
#define control(m,o,addr,s,n) control_hc(m,o,XR_OHCI0_BASE,addr,s,n)
/* Keep subsequent failures visible when an early PCM expectation fails. */
static unsigned failure_lines[32],late_periods,late_accept,late_paced,late_events;
int main(void){WHBProcInit();unsigned checks=0,fail=0;
#define CHECK(x) do{checks++;if(!(x)){if(fail<32)failure_lines[fail]=__LINE__;fail++;}}while(0)
    {
        uint64_t next=0;
        unsigned pulses=0;
        for(unsigned frame=0;frame<1800;frame++)
            pulses+=xr_lan_due(frame*100000000ull,&next);
        CHECK(pulses==180);
        CHECK(xr_lan_due(180000000000ull,&next));
        CHECK(!xr_lan_due(180000000001ull,&next));
        CHECK(xr_lan_due(181000000000ull,&next));
    }
    XrMemory m={0};bool ready=xr_memory_init(&m);CHECK(ready);
    if(ready){uint64_t v=0;CHECK(((uintptr_t)m.ram&4095)==0);CHECK(xr_guest_load(&m,0,8,&v)&&v==0);CHECK(xr_guest_store(&m,3,8,UINT64_C(0x1122334455667788)));CHECK(xr_guest_load(&m,0x80000003,8,&v)&&v==UINT64_C(0x1122334455667788));uint8_t b[8];CHECK(xr_memory_read(&m,3,b,8)&&b[0]==0x88&&b[7]==0x11);CHECK(xr_guest_store(&m,XR_RAM_BYTES-2,4,0xaabbccdd));CHECK(xr_guest_load(&m,XR_RAM_BYTES-2,4,&v)&&v==0xaabbccdd);CHECK(xr_ram_span(&m,XR_RAM_BYTES-2,4)==NULL);CHECK(!xr_guest_load(&m,0x74000000,4,&v));CHECK(!xr_guest_load(&m,0xf3fffffe,4,&v)&&!xr_guest_load(&m,0xf4000000,1,&v)&&!xr_guest_load(&m,0xefffffff,1,&v));CHECK(!xr_guest_store(&m,XR_NV2A_BASE,4,1));xr_memory_bind(&m,(XrMmioDevice){&reg,rd,wr},(XrMmioDevice){&reg,rd,wr});CHECK(xr_guest_store(&m,XR_NV2A_BASE+0x100,4,0x12345678)&&reg.off==0x100);CHECK(xr_guest_load(&m,XR_NV2A_BASE+0x100,4,&v)&&v==0x12345678);CHECK(xr_guest_store(&m,XR_APU_BASE+4,4,0x9876)&&reg.off==4);CHECK(!xr_guest_store(&m,XR_APU_BASE+1,4,0));CHECK(!xr_guest_store(&m,0xfe880000,4,0));/* Fast scalar and bus paths agree, and no fast span bypasses rights. */
        const uint32_t a=0x10000;uint8_t *p=m.ram+a;
        for(unsigned n=1;n<=8;n*=2){uint64_t x=UINT64_C(0x123456789abcdef0),mask=UINT64_MAX>>(64-8*n);
            CHECK(xr_ram_scalar_ptr(&m,a,n,XR_ACCESS_WRITE)==p);
            CHECK(xr_guest_store(&m,a,n,x));
            CHECK(xr_guest_load(&m,0x80000000u+a,n,&v)&&v==(x&mask));
            CHECK(xr_ram_scalar_read(p,n)==(x&mask));
            CHECK(xr_ram_scalar_ptr(&m,0xf0000000u+a,n,XR_ACCESS_READ)==p);
            uint8_t expected[8];for(unsigned k=0;k<n;k++)expected[k]=(uint8_t)(x>>(k*8));
            CHECK(!memcmp(expected,p,n));
        }
        CHECK(!xr_ram_scalar_ptr(&m,a+1,4,XR_ACCESS_READ));
        CHECK(!xr_ram_scalar_ptr(&m,XR_KERNEL_DATA_BASE,4,XR_ACCESS_READ));
        CHECK(!xr_ram_scalar_ptr(&m,XR_NV2A_BASE,4,XR_ACCESS_READ));
        CHECK(!xr_ram_scalar_ptr(&m,XR_MMIO_ALIAS_BASE,4,XR_ACCESS_READ));
        CHECK(!xr_ram_scalar_ptr(&m,0x74000000,4,XR_ACCESS_READ));
        for(unsigned k=0;k<2;k++){
            __atomic_store_n(m.page_protect+(a>>12),k?1:2,__ATOMIC_RELEASE);
            CHECK(!xr_ram_scalar_ptr(&m,a,4,XR_ACCESS_WRITE)&&!xr_guest_store(&m,0x80000000u+a,4,1));
            CHECK((xr_ram_scalar_ptr(&m,a,4,XR_ACCESS_READ)!=NULL)==!k);
            CHECK(xr_guest_load(&m,a,4,&v)==!k);
        }
        __atomic_store_n(m.page_protect+(a>>12),0,__ATOMIC_RELEASE);
        __atomic_store_n(m.page_protect+(a>>12)+1,1,__ATOMIC_RELEASE);
        CHECK(!xr_guest_store(&m,a+4094,4,0x12345678));
        CHECK(!xr_guest_load(&m,a+4094,4,&v));
        __atomic_store_n(m.page_protect+(a>>12)+1,0,__ATOMIC_RELEASE);
        XrOhci *ohci=xr_ohci_create(&m);CHECK(ohci!=NULL);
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
            CHECK(xr_ohci_attach_gamepad(ohci,xid_test_input,NULL));
            CHECK(xr_guest_store(&m,XR_OHCI1_BASE+0x10,4,0x80000040));
            CHECK(xr_ohci_attach_second(ohci,xid_test_input,NULL));
            CHECK(xr_ohci_irq_pending(&m,9));
            CHECK(xr_guest_store(&m,XR_OHCI1_BASE+12,4,64)&&!xr_ohci_irq_pending(&m,9));
            CHECK(xr_guest_load(&m,XR_OHCI1_BASE+0x54,4,&v)&&(v&0x10101)==0x10101);
            CHECK(xr_guest_load(&m,XR_OHCI0_BASE+0x54,4,&v)&&(v&0x10101)==0x10101);
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+0x54,4,0x10010)&&xr_guest_load(&m,XR_OHCI0_BASE+0x54,4,&v)&&(v&0x100003)==0x100003);
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+0x54,4,0x100000));
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+0xc,4,0xffffffffu));
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+0x10,4,0x80000002)&&xr_guest_store(&m,XR_OHCI0_BASE+4,4,0x94));
            const uint8_t device[]={0x80,6,0,1,0,0,18,0},address[]={0,5,7,0,0,0,0,0},
                config[]={0x80,6,0,2,0,0,32,0},setconfig[]={0,9,1,0,0,0,0,0},
                xid[]={0xc1,6,0,0x42,0,0,16,0};
            CHECK(control(&m,ohci,0,device,18));
            CHECK(xr_guest_load(&m,0x6020,2,&v)&&v==0x112);
            CHECK(xr_guest_load(&m,0x6028,4,&v)&&v==0x0289045e);
            CHECK(control(&m,ohci,0,address,0));
            CHECK(control(&m,ohci,7,config,32));
            CHECK(xr_guest_load(&m,0x602e,2,&v)&&v==0x4258);
            CHECK(control(&m,ohci,7,setconfig,0));
            CHECK(control(&m,ohci,7,xid,16));
            CHECK(xr_guest_load(&m,0x6020,4,&v)&&v==0x01004210);
            CHECK(xr_guest_load(&m,0x6026,2,&v)&&v==0x0614);
            uint32_t ie[]={7|(1u<<7)|(2u<<11)|(32u<<16),0x5220,0x5210,0};
            uint32_t it[]={0xf0140000,0x2bb,0x5220,0x2ce};
            CHECK(words(&m,0x5200,ie,4)&&words(&m,0x5210,it,4));
            for(unsigned i=0;i<32;i++)CHECK(xr_guest_store(&m,0x4000+i*4,4,0x5200));
            xr_sleep_ns(2000000);xr_ohci_tick(ohci);
            CHECK(xr_ohci_irq_pending(&m,1)&&xid_reports==1);
            CHECK(xr_guest_load(&m,0x800002bb,4,&v)&&v==0x00101400);
            CHECK(xr_guest_load(&m,0x800002bf,1,&v)&&v==255);
            CHECK(xr_guest_load(&m,0x800002c7,2,&v)&&v==0x1234);
            CHECK(xr_guest_load(&m,0x5210,4,&v)&&(v>>28)==0);
            CHECK(xr_guest_load(&m,0x4084,4,&v)&&v==0x5210);
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+0xc,4,2));
            xr_sleep_ns(2000000);xr_ohci_tick(ohci);CHECK(xid_reports==1&&!xr_ohci_irq_pending(&m,1));
            ie[0]=7|(2u<<7)|(1u<<11)|(32u<<16);ie[2]=0x5210;
            it[0]=0xf0080000;it[1]=0x6100;it[3]=0x6105;
            CHECK(words(&m,0x5200,ie,4)&&words(&m,0x5210,it,4));
            CHECK(xr_guest_store(&m,0x6100,4,0x12340600)&&xr_guest_store(&m,0x6104,2,0xfedc));
            xr_sleep_ns(2000000);xr_ohci_tick(ohci);
            CHECK(motor_port==0&&motor_left==0x1234&&motor_right==0xfedc);
            /* Hand the test HCCA to HC1 only after quiescing HC0. */
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+4,4,0));
            CHECK(xr_guest_store(&m,XR_OHCI1_BASE+0x54,4,0x10010));
            CHECK(xr_guest_store(&m,XR_OHCI1_BASE+0x18,4,0x4000));
            CHECK(xr_guest_store(&m,XR_OHCI1_BASE+0x10,4,0x80000002));
            CHECK(xr_guest_store(&m,XR_OHCI1_BASE+4,4,0x90));
            CHECK(control_hc(&m,ohci,XR_OHCI1_BASE,0,device,18));
            CHECK(control_hc(&m,ohci,XR_OHCI1_BASE,0,address,0));
            CHECK(control_hc(&m,ohci,XR_OHCI1_BASE,7,setconfig,0));
            ie[0]=7|(1u<<7)|(2u<<11)|(32u<<16);ie[2]=0x5210;
            it[0]=0xf0140000;it[1]=0x6400;it[3]=0x6413;
            CHECK(words(&m,0x5200,ie,4)&&words(&m,0x5210,it,4));
            CHECK(xr_guest_store(&m,XR_OHCI1_BASE+4,4,0x94));
            xr_sleep_ns(3000000);xr_ohci_tick(ohci);
            CHECK(xr_ohci_irq_pending(&m,9)&&xid_reports==2);
            CHECK(xr_guest_load(&m,0x6400,4,&v)&&v==0x00101400);
            xr_ohci_destroy(ohci);CHECK(!xr_guest_load(&m,XR_OHCI0_BASE,4,&v));
            /* Reboot with only one live root hub. Connect an XID after
             * 1000 USB frames while the original address is still active. */
            ohci=xr_ohci_create(&m);
            CHECK(ohci&&xr_ohci_attach_gamepad(ohci,xid_test_input,NULL));
            CHECK(!xr_ohci_hotplug_second(ohci,xid_test_input,NULL));
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+0x54,4,0x10010));
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+0x18,4,0x4000));
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+4,4,0x90));
            CHECK(control(&m,ohci,0,address,0)&&control(&m,ohci,7,setconfig,0));
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+0x54,4,0x1f0000));
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+12,4,64));
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+16,4,0x80000040));
            xr_sleep_ns(1010000000);xr_ohci_tick(ohci);
            CHECK(xr_guest_load(&m,XR_OHCI0_BASE+60,4,&v)&&v>1000);
            CHECK(!xr_ohci_irq_pending(&m,1)&&xr_ohci_hotplug_second(ohci,xid_test_input,NULL));
            CHECK(xr_ohci_irq_pending(&m,1)&&!xr_ohci_irq_pending(&m,9));
            CHECK(xr_guest_load(&m,XR_OHCI0_BASE+0x58,4,&v)&&(v&0x10101)==0x10101);
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+0x58,4,0x10010));
            const uint8_t addr8[]={0,5,8,0,0,0,0,0};
            CHECK(control(&m,ohci,0,device,18)&&control(&m,ohci,0,addr8,0));
            CHECK(control(&m,ohci,8,config,32)&&control(&m,ohci,8,setconfig,0));
            CHECK(control(&m,ohci,7,xid,16)&&control(&m,ohci,8,xid,16));
            ie[0]=8|(1u<<7)|(2u<<11)|(32u<<16);ie[2]=0x5210;
            CHECK(words(&m,0x5200,ie,4)&&words(&m,0x5210,it,4));
            CHECK(xr_guest_store(&m,XR_OHCI0_BASE+4,4,0x94));
            xr_sleep_ns(3000000);xr_ohci_tick(ohci);
            CHECK(xid_reports==3);
            xr_ohci_destroy(ohci);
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
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20350,4,1)&&xr_guest_load(&m,XR_APU_BASE+0x20350,4,&v)&&v==1);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20370,4,0)&&xr_guest_load(&m,XR_APU_BASE+0x20370,4,&v)&&v==0);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20370,4,1)&&xr_guest_load(&m,XR_APU_BASE+0x20370,4,&v)&&v==1);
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
            /* Initial bank A empty. Eight four-frame segments in B must
             * notify B once only, including after a rejected period. */
            CHECK(xr_ssl_ready(0,8)&&xr_ssl_ready(1,0)&&!xr_ssl_ready(0,0));
            for(unsigned j=0;j<8;j++)
                CHECK(xr_guest_store(&m,0x9000+j*8,4,0xe000)&&xr_guest_store(&m,0x9004+j*8,4,0x850004));
            for(unsigned j=0;j<4;j++)CHECK(xr_guest_store(&m,0xe000+j*4,4,0x12341234));
            CHECK(xr_guest_store(&m,0x986e,2,0x8000)&&xr_guest_store(&m,0x987e,2,0x8000));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x2035c,4,8));
            xr_apu_stream_set_sink(apu,pcm_reject);
            CHECK(!xr_apu_stream_step(apu)&&xr_guest_load(&m,0x987e,2,&v)&&v==0x8000);
            xr_apu_stream_set_sink(apu,pcm_submit);
            CHECK(xr_apu_stream_step(apu)==32&&pcm_first==0x1234);
            CHECK(xr_guest_load(&m,0x987e,2,&v)&&v==0x101&&xr_guest_load(&m,0x986e,2,&v)&&v==0x8000);
            CHECK(!xr_apu_stream_step(apu)&&xr_apu_clock(apu,&c0)&&c0.ssl_packets==1);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x61)&&!xr_apu_irq_pending(&m));
            pcm_frames=0;pcm_first=0;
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
            /* No silent padding at a scatter/gather or SSL bank boundary.
             * B contains 1+2 frames and A the remaining 29. Rejecting a
             * mixed slice must preserve both notifiers and the cursor. */
            CHECK(xr_guest_store(&m,0x986e,2,0x8000)&&xr_guest_store(&m,0x987e,2,0x8000));
            uint32_t split[]={0xe000,0x850001,0xe004,0x850002,0xe00c,0x85001d};
            CHECK(words(&m,0x9000,split,6)&&xr_guest_store(&m,0xe004,4,0x30002000));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x2035c,4,2)&&xr_guest_store(&m,XR_APU_BASE+0x20320,4,0x201));
            xr_apu_stream_set_sink(apu,pcm_reject);CHECK(xr_apu_stream_step(apu)==0);
            CHECK(xr_guest_load(&m,0x986e,2,&v)&&v==0x8000&&xr_guest_load(&m,0x987e,2,&v)&&v==0x8000);
            xr_apu_stream_set_sink(apu,pcm_submit);CHECK(xr_apu_stream_step(apu)==32);
            CHECK(pcm_pair[0]==0x1000&&pcm_pair[2]==0x2000&&pcm_pair[3]==0x3000);
            CHECK(xr_guest_load(&m,0x986e,2,&v)&&v==0x101&&xr_guest_load(&m,0x987e,2,&v)&&v==0x101);
            CHECK(xr_apu_clock(apu,&c0)&&c0.ssl_packets==4);
            /* A late refill must not replay either released descriptor. A
             * 512-frame bank must consume exactly sixteen AX periods. */
            CHECK(xr_guest_store(&m,0x987e,2,0x8000)&&xr_guest_store(&m,0x9004,4,0x850200));
            bool loaded=true;
            for(unsigned i=0;i<512;i++)if(!xr_guest_store(&m,0xe000+4*i,4,0x70006000))loaded=false;
            CHECK(loaded);
            xr_sleep_ns(12000000);
            CHECK(xr_apu_stream_step(apu)==0&&xr_guest_load(&m,0x987e,2,&v)&&v==0x8000);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x2035c,4,1));
            unsigned accepted=0,prior=0;bool continuous=true;
            while(accepted<40&&xr_apu_stream_step(apu)==32){
                accepted++;
                if(pcm_pair[0]!=0x6000||pcm_pair[1]!=0x7000||!xr_guest_load(&m,0x70d8,4,&v))continuous=false;
                unsigned pos=(unsigned)v&0xffffff;
                if(pos&&pos<prior)continuous=false;
                prior=pos;
            }
            late_accept=accepted;
            CHECK(continuous&&accepted==16);
            CHECK(xr_apu_clock(apu,&c1)&&c1.ssl_packets==5&&c1.ssl_starvations==c0.ssl_starvations+1&&c1.ssl_paced_periods==0);
            late_periods=c1.vp_frames-c0.vp_frames;
            late_events=c1.ssl_starvations-c0.ssl_starvations;
            late_paced=c1.ssl_paced_periods;
            CHECK(xr_guest_load(&m,0x987e,2,&v)&&v==0x101);
            CHECK(xr_guest_store(&m,0x9004,4,0x850020)&&xr_guest_store(&m,XR_APU_BASE+0x20320,4,1));
            CHECK(xr_apu_stream_step(apu)==32&&xr_apu_stream_step(apu)==0);
            /* Continuous 44.1 kHz PCM. Two eight-entry banks, 640 ms
             * total. Odd SG splits exercise phase carry on both sides. */
            const unsigned aa=XR_APU_BASE+0x20320,bb=XR_APU_BASE+0x2035c;
            XrSslPlayback t;
            source_id=23;
            CHECK(!xr_apu_watch_ssl_pcm(apu,1,NULL,44100));
            CHECK(!xr_apu_watch_ssl_pcm(apu,1,active_source,48001));
            CHECK(xr_apu_watch_ssl_pcm(apu,1,active_source,44100));
            CHECK(!xr_apu_ssl_playback(apu,0xffff,&t)&&!xr_apu_ssl_playback(apu,1,NULL));
            loaded=true;
            for(unsigned i=0;i<2048;i++)
                if(!xr_guest_store(&m,0xe000+4*i,4,0xe0002000))loaded=false;
            CHECK(loaded);
            for(unsigned i=0;i<16;i++){
                CHECK(xr_guest_store(&m,0x9008+8*i,4,0xe000)&&
                      xr_guest_store(&m,0x900c+8*i,4,0x850000+(i&1?1765:1763)));
            }
            CHECK(xr_guest_store(&m,0x986e,2,0x8000)&&xr_guest_store(&m,0x987e,2,0x8000));
            CHECK(xr_guest_store(&m,aa,4,0x108)&&xr_apu_clock(apu,&c0));
            xr_apu_stream_set_sink(apu,pcm_capture);
            for(unsigned i=0;i<8;i++)CHECK(!xr_apu_stream_step(apu));
            CHECK(xr_apu_ssl_playback(apu,1,&t)&&t.prefill_periods==8&&!t.source_q16&&!t.output_frames);
            CHECK(xr_guest_load(&m,0x986e,2,&v)&&v==0x8000);
            CHECK(xr_guest_store(&m,bb,4,0x908));
            xr_apu_stream_set_sink(apu,pcm_reject);
            CHECK(!xr_apu_stream_step(apu)&&xr_apu_ssl_playback(apu,1,&t)&&!t.source_q16);
            xr_apu_stream_set_sink(apu,pcm_capture);
            continuous=true;
            for(unsigned i=1;i<=960;i++){
                if(xr_apu_stream_step(apu)!=32)continuous=false;
                if(i==1)CHECK(pcm_block[0]>0&&pcm_block[0]<pcm_block[62]&&pcm_block[62]<8192);
                if(i>3&&i<=957&&(pcm_block[0]!=8192||pcm_block[63]!=-8192))continuous=false;
                if(i%5==0&&(!xr_apu_ssl_playback(apu,1,&t)||
                   t.source_q16!=((uint64_t)(i/5)*147<<16)||t.output_frames!=32*i))continuous=false;
                /* The preceding one-shot finished A. B is next. */
                if(i==479)CHECK(xr_guest_load(&m,0x987e,2,&v)&&v==0x8000);
                if(i==480)CHECK(xr_guest_load(&m,0x987e,2,&v)&&v==0x101&&
                                xr_guest_load(&m,0x986e,2,&v)&&v==0x8000);
                if(i>957)CHECK(pcm_block[0]>pcm_block[62]&&pcm_block[63]==-pcm_block[62]);
            }
            CHECK(continuous&&pcm_block[62]==0&&!xr_apu_stream_step(apu));
            CHECK(xr_guest_load(&m,0x987e,2,&v)&&v==0x101);
            CHECK(xr_apu_ssl_playback(apu,1,&t)&&t.drains==1&&t.output_frames==30720&&
                  t.source_q16==((uint64_t)28224<<16));
            CHECK(xr_apu_clock(apu,&c1)&&c1.ssl_packets==c0.ssl_packets+2&&
                  !c1.ssl_paced_periods&&!c1.ssl_guarded_banks&&!c1.ssl_burst_periods);
            /* Refill B alone after a drain. AX backpressure must not
             * reprime this owner or advance its phase on a rejected mix. */
            CHECK(xr_guest_store(&m,bb,4,0x902));
            xr_apu_stream_set_sink(apu,pcm_reject);
            CHECK(!xr_apu_stream_step(apu));
            CHECK(xr_apu_ssl_playback(apu,1,&t)&&t.prefill_periods==8&&t.output_frames==30720);
            xr_apu_stream_set_sink(apu,pcm_capture);
            CHECK(xr_apu_stream_step(apu)==32&&pcm_block[0]>0&&pcm_block[0]<128);
            CHECK(xr_apu_ssl_playback(apu,1,&t)&&t.prefill_periods==8&&
                  !t.single_bank_starts&&t.output_frames==30752);
            CHECK(xr_guest_store(&m,aa,4,0x102));
            continuous=true;
            for(unsigned i=1;i<125;i++)if(xr_apu_stream_step(apu)!=32)continuous=false;
            CHECK(continuous&&xr_apu_clock(apu,&c1)&&c1.ssl_packets==c0.ssl_packets+3);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20140,4,0x40001)&&!xr_apu_stream_step(apu));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20140,4,1)&&xr_apu_stream_step(apu)==32);
            CHECK(xr_apu_ssl_playback(apu,1,&t)&&t.prefill_periods==8&&t.output_frames==34752);
            source_id=0;
            for(unsigned i=1;i<115;i++)if(xr_apu_stream_step(apu)!=32)continuous=false;
            CHECK(continuous&&!xr_apu_stream_step(apu)&&pcm_block[62]==0);
            CHECK(xr_apu_ssl_playback(apu,1,&t)&&t.drains==1&&t.output_frames==38400&&
                  t.source_q16==((uint64_t)35280<<16));
            CHECK(xr_apu_clock(apu,&c1)&&c1.ssl_packets==c0.ssl_packets+4);
            /* Untagged material on the same handle is at guest pitch. */
            CHECK(xr_guest_store(&m,0x9004,4,0x850060)&&xr_guest_store(&m,aa,4,1));
            CHECK(xr_apu_stream_step(apu)==32&&pcm_block[0]==8192);
            CHECK(xr_apu_stream_step(apu)==32&&xr_apu_stream_step(apu)==32&&!xr_apu_stream_step(apu));
            CHECK(xr_apu_ssl_playback(apu,1,&t)&&t.output_frames==38400);
            /* Asymmetric B+A. After the private copy, destroy the source
             * immediately. Every period must still read its own ramp. */
            source_id=24;
            for(unsigned i=0;i<8;i++)CHECK(xr_guest_store(&m,0x900c+8*i,4,0x850800));
            loaded=true;
            for(unsigned i=0;i<2048;i++)if(!xr_guest_store(&m,0xe000+4*i,4,0xe0002000+i))loaded=false;
            CHECK(loaded&&xr_guest_store(&m,0x987e,2,0x8000)&&xr_guest_store(&m,0x986e,2,0x8000));
            CHECK(xr_guest_store(&m,bb,4,0x108)&&xr_guest_store(&m,aa,4,1)&&xr_apu_clock(apu,&c0));
            xr_apu_stream_set_sink(apu,pcm_reject);
            CHECK(!xr_apu_stream_step(apu)&&xr_guest_load(&m,0x987e,2,&v)&&v==0x8000);
            CHECK(xr_apu_ssl_playback(apu,1,&t)&&!t.reserves);
            xr_apu_stream_set_sink(apu,pcm_capture);
            CHECK(xr_apu_stream_step(apu)==32&&xr_guest_load(&m,0x987e,2,&v)&&v==0x101);
            CHECK(xr_apu_ssl_playback(apu,1,&t)&&t.reserves==1&&t.output_frames==38432);
            CHECK(!xr_apu_watch_ssl(apu,1,NULL));
            loaded=true;
            for(unsigned i=0;i<2048;i++)if(!xr_guest_store(&m,0xe000+4*i,4,0xf0001000))loaded=false;
            CHECK(loaded);
            xr_apu_stream_set_sink(apu,pcm_reject);
            CHECK(!xr_apu_stream_step(apu)&&xr_apu_ssl_playback(apu,1,&t)&&t.output_frames==38432);
            xr_apu_stream_set_sink(apu,pcm_capture);
            continuous=true;
            for(unsigned i=1;i<561;i++){
                if(xr_apu_stream_step(apu)!=32)continuous=false;
                unsigned pos=(i*32*147/160)%2048;
                if(i>=3&&i<558&&(pcm_block[0]!=8192+(int)pos||pcm_block[1]!=-8192))continuous=false;
                if(i==557)CHECK(xr_guest_load(&m,0x986e,2,&v)&&v==0x8000);
                if(i==558)CHECK(pcm_block[0]>0&&pcm_block[0]<=4096);
            }
            CHECK(continuous&&!xr_apu_stream_step(apu)&&xr_guest_load(&m,0x986e,2,&v)&&v==0x101);
            CHECK(xr_apu_ssl_playback(apu,1,&t)&&t.reserves==1&&t.output_frames==38400+17938);
            CHECK(xr_apu_clock(apu,&c1)&&c1.ssl_packets==c0.ssl_packets+2);
            for(unsigned pass=0;pass<2;pass++){
                unsigned peer=pass?12:8;
                unsigned frames=((16+peer)*2048*160+146)/147,periods=(frames+31)/32;
                /* Exercise 16+8 and 16+12 handoffs. The 16-entry B bank can be
                 * reused immediately after the first accepted period. A
                 * rejected period must neither retire nor consume it. */
                source_id=103+pass;
                CHECK(xr_apu_watch_ssl_pcm(apu,1,active_source,44100));
                loaded=true;
                for(unsigned i=0;i<16+peer;i++)
                    if(!xr_guest_store(&m,0x9008+i*8,4,0xe000)||
                       !xr_guest_store(&m,0x900c+i*8,4,0x850800))loaded=false;
                CHECK(loaded&&xr_guest_store(&m,0x987e,2,0x8000)&&
                      xr_guest_store(&m,0x986e,2,0x8000)&&
                      xr_guest_store(&m,bb,4,0x110)&&xr_guest_store(&m,aa,4,(0x1100u|peer))&&
                      xr_apu_clock(apu,&c0));
                xr_apu_stream_set_sink(apu,pcm_reject);
                CHECK(!xr_apu_stream_step(apu)&&xr_guest_load(&m,0x987e,2,&v)&&v==0x8000);
                xr_apu_stream_set_sink(apu,pcm_capture);
                CHECK(xr_apu_stream_step(apu)==32&&xr_guest_load(&m,0x987e,2,&v)&&v==0x101&&
                      xr_guest_load(&m,0x986e,2,&v)&&v==0x8000&&
                      xr_apu_ssl_playback(apu,1,&t)&&t.reserves==1&&t.output_frames==32);
                for(unsigned i=0;i<2048;i++)
                    if(!xr_guest_store(&m,0xe000+4*i,4,0xf0000800))loaded=false;
                CHECK(loaded&&xr_apu_clock(apu,&c1)&&c1.ssl_packets==c0.ssl_packets+1);
                c0=c1;
                continuous=true;
                for(unsigned i=1;i<periods;i++){
                    if(xr_apu_stream_step(apu)!=32)continuous=false;
                    if(i>=3&&i<periods-4&&(pcm_block[0]!=(i<1115?4096:2048)||pcm_block[1]!=-4096))
                        continuous=false;
                    if(i==999)CHECK(xr_apu_ssl_playback(apu,1,&t)&&t.output_frames==32000&&
                                    t.source_q16==((uint64_t)29400<<16));
                }
                CHECK(continuous&&!xr_apu_stream_step(apu)&&xr_guest_load(&m,0x986e,2,&v)&&v==0x101);
                CHECK(xr_apu_ssl_playback(apu,1,&t)&&t.reserves==1&&t.output_frames==frames);
                CHECK(xr_apu_clock(apu,&c1)&&c1.ssl_packets==c0.ssl_packets+1&&
                      c1.ssl_starvations==c0.ssl_starvations);
                for(unsigned i=0;i<2048;i++)
                    if(!xr_guest_store(&m,0xe000+4*i,4,0xf0001000))loaded=false;
                CHECK(loaded);
            }
            /* One bank can be the producer's entire outstanding batch.
             * Replay A=2 B=0 and B=2 A=0 at 44.1 kHz. Reject the first
             * eligible period. The retry cannot wait another 250 ms. */
            CHECK(xr_apu_watch_ssl_pcm(apu,1,active_source,44100));
            CHECK(xr_guest_store(&m,0x900c,4,0x850000+1763)&&
                  xr_guest_store(&m,0x9014,4,0x850000+1765));
            for(unsigned pass=0;pass<3;pass++){
                source_id=25+pass; /* Fresh producer on the same handle. */
                unsigned bank=pass==1?bb:aa,done=pass==1?0x987e:0x986e;
                unsigned peer=pass==1?0x986e:0x987e;
                CHECK(xr_guest_store(&m,done,2,0x8000)&&xr_guest_store(&m,peer,2,0x8000));
                CHECK(xr_guest_store(&m,bank,4,0x102)&&xr_apu_clock(apu,&c0));
                CHECK(!xr_apu_stream_step(apu));
                if(pass<2){
                    xr_sleep_ns(120000000);
                    CHECK(!xr_apu_stream_step(apu));
                    CHECK(xr_guest_store(&m,bank,4,0x102));
                    xr_sleep_ns(150000000);
                    xr_apu_stream_set_sink(apu,pcm_reject);
                    CHECK(!xr_apu_stream_step(apu));
                    CHECK(xr_apu_ssl_playback(apu,1,&t)&&t.single_bank_starts==pass&&
                          t.output_frames==pass*3840);
                    xr_apu_stream_set_sink(apu,pcm_capture);
                }else{
                    /* EOF during prefill must release the queued PCM at
                     * native rate even before the first accepted period. */
                    source_id=0;
                }
                CHECK(xr_guest_load(&m,done,2,&v)&&v==0x8000);
                CHECK(xr_apu_stream_step(apu)==32&&pcm_block[0]>0&&pcm_block[0]<128);
                continuous=true;
                for(unsigned i=1;i<120;i++)if(xr_apu_stream_step(apu)!=32)continuous=false;
                CHECK(continuous&&!xr_apu_stream_step(apu));
                CHECK(xr_guest_load(&m,done,2,&v)&&v==0x101);
                CHECK(xr_guest_load(&m,peer,2,&v)&&v==0x8000);
                CHECK(xr_apu_clock(apu,&c1)&&c1.ssl_packets==c0.ssl_packets+1);
                CHECK(xr_apu_ssl_playback(apu,1,&t)&&t.single_bank_starts==(pass==0?1:2)&&
                      t.output_frames==(pass+1)*3840&&t.source_q16==((uint64_t)(pass+1)*3528<<16));
            }
            /* The next owner cannot inherit an expired wait. EOF before
             * its first AX period must still drain the tagged 44.1 kHz tail. */
            CHECK(xr_apu_watch_ssl_pcm(apu,1,active_source,44100));
            source_id=26;
            CHECK(xr_guest_store(&m,aa,4,0x102)&&!xr_apu_stream_step(apu));
            xr_sleep_ns(270000000);
            source_id=27;
            CHECK(!xr_apu_stream_step(apu));
            source_id=0;
            continuous=true;
            for(unsigned i=0;i<120;i++)if(xr_apu_stream_step(apu)!=32)continuous=false;
            CHECK(continuous&&!xr_apu_stream_step(apu)&&xr_apu_ssl_playback(apu,1,&t)&&
                  t.single_bank_starts==0&&t.output_frames==3840&&t.source_q16==((uint64_t)3528<<16));
            for(unsigned i=0;i<960;i++)if(!xr_guest_store(&m,0xe000+4*i,4,0xe0002000))loaded=false;
            CHECK(loaded);
            CHECK(xr_apu_watch_ssl(apu,1,NULL));
            xr_apu_stream_set_sink(apu,pcm_submit);
            for(unsigned i=0;i<16;i++)CHECK(xr_guest_store(&m,0x900c+8*i,4,0x8503c0));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x61)&&!xr_apu_irq_pending(&m));
            CHECK(xr_guest_store(&m,0x987e,2,0x8000));
            pcm_frames=0;pcm_first=0;
            /* Shadow state at both ends of VP configuration, and documented masks. */
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20100,4,0x10203040)&&xr_guest_load(&m,XR_APU_BASE+0x20100,4,&v)&&v==0x10203040);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20ffc,4,0x89abcdef)&&xr_guest_load(&m,XR_APU_BASE+0x20ffc,4,&v)&&v==0x89abcdef);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20200,4,0xff)&&xr_guest_load(&m,XR_APU_BASE+0x20200,4,&v)&&v==7);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20128,4,1)&&xr_guest_load(&m,XR_APU_BASE+0x20128,4,&v)&&v==1);
            CHECK(xr_guest_load(&m,0x70d4,4,&v)&&!(v&0x200000));
            CHECK(xr_guest_load(&m,0x987e,2,&v)&&v==0x0101&&xr_apu_irq_pending(&m));
            CHECK(!xr_guest_store(&m,XR_APU_BASE+0x20128,4,0xffff));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1504,4,0x8000)&&xr_guest_store(&m,XR_APU_BASE+0x1100,4,0));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1004,4,0x71));xr_apu_tick(apu);
            /* An unrelated PIO method races the ISR before it can read
             * the latched idle handle. Acknowledge first, then read. */
            CHECK(xr_guest_load(&m,XR_APU_BASE+0x1000,4,&v)&&(v&0x10));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x202f8,4,2));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x202fc,4,0));
            CHECK(xr_guest_load(&m,XR_APU_BASE+0x1300,4,&v)&&v==0x8000);
            CHECK(xr_guest_load(&m,XR_APU_BASE+0x1304,4,&v)&&v==1);
            CHECK(xr_guest_load(&m,XR_APU_BASE+0x1100,4,&v)&&(v&0xfe0)==0xfe0);
            /* Model the guest track-completion callback: unlink exactly
             * the reported voice, submit new B-only PCM, then restart. */
            CHECK(xr_guest_load(&m,XR_APU_BASE+0x1304,4,&v)&&v==1);
            uint32_t next_voice=(uint32_t)v;
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x2054,4,0xffff)&&
                  xr_guest_store(&m,XR_APU_BASE+0x1100,4,0));
            xr_apu_tick(apu);CHECK(!xr_apu_irq_pending(&m));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x202f8,4,next_voice)&&
                  xr_guest_store(&m,0x987e,2,0x8000)&&xr_guest_store(&m,0x986e,2,0x8000));
            CHECK(xr_guest_store(&m,0x9200,4,0xf000)&&xr_guest_store(&m,0x9204,4,0x850020)&&
                  xr_guest_store(&m,0xf000,4,0x3abc1234)&&xr_guest_store(&m,XR_APU_BASE+0x2035c,4,0x4001));
            CHECK(xr_apu_clock(apu,&c0)&&!xr_apu_stream_step(apu));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20124,4,0x22000000|next_voice));
            CHECK(xr_apu_stream_step(apu)==32&&pcm_pair[0]==0x1234&&pcm_pair[1]==0x3abc);
            CHECK(xr_guest_load(&m,0x987e,2,&v)&&v==0x101&&xr_guest_load(&m,0x986e,2,&v)&&v==0x8000);
            CHECK(xr_apu_clock(apu,&c1)&&c1.ssl_packets==c0.ssl_packets+1&&!xr_apu_stream_step(apu));
            /* Lose the interrupt for a short A packet, then race its
             * completion with the guest's late NOTIFICATION_IN_PROGRESS.
             * B is already empty. Model the driver refilling B only on IRQ. */
            source_id=7;
            CHECK(!xr_apu_watch_ssl(apu,0xffff,active_source)&&xr_apu_watch_ssl(apu,1,active_source));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71)&&
                  xr_guest_store(&m,XR_APU_BASE+0x20320,4,0x4001));
            CHECK(xr_apu_stream_step(apu)==32&&xr_apu_irq_pending(&m));
            CHECK(xr_guest_load(&m,0x986e,2,&v)&&v==0x0101&&xr_apu_clock(apu,&c0));
            CHECK(xr_guest_store(&m,0x986f,1,0x80)&&xr_guest_store(&m,0x987e,2,0x8000)&&
                  xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71)&&!xr_apu_irq_pending(&m));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20140,4,0x40001));
            xr_sleep_ns(120000000);
            CHECK(!xr_apu_stream_step(apu)&&!xr_apu_irq_pending(&m));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20140,4,1)&&xr_guest_store(&m,XR_APU_BASE+0x202fc,4,1));
            CHECK(!xr_apu_stream_step(apu)&&!xr_apu_irq_pending(&m));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x202fc,4,0));
            int before_wake=pcm_frames;
            CHECK(!xr_apu_stream_step(apu)&&xr_apu_irq_pending(&m)&&pcm_frames==before_wake);
            CHECK(xr_guest_load(&m,0x986e,2,&v)&&v==0x0101&&xr_guest_load(&m,0x987e,2,&v)&&v==0x8000);
            CHECK(xr_apu_clock(apu,&c1)&&c0.ssl_packets==c1.ssl_packets);
            if(xr_apu_irq_pending(&m)){
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71)&&
                      xr_guest_store(&m,XR_APU_BASE+0x20320,4,0)&&
                      xr_guest_store(&m,0xf000,4,0x55663344)&&
                      xr_guest_store(&m,XR_APU_BASE+0x2035c,4,0x4001));
            }
            CHECK(xr_apu_stream_step(apu)==32&&pcm_pair[0]==0x3344&&pcm_pair[1]==0x5566);
            CHECK(xr_apu_clock(apu,&c1)&&c1.ssl_packets==c0.ssl_packets+1);
            /* Empty FIFO head with a completed peer. A was retired by the
             * driver above. Only B is still outstanding. A busy head must
             * no longer hide B from a driver which polls A first. Exercise
             * both orders, then repeat with a fresh in-progress word that
             * must remain unchanged even beside a completed peer. */
            for(unsigned pass=0;pass<4;pass++){
                unsigned head=pass&1u;
                bool fresh=pass>=2;
                uint32_t notify=0x986e + 16*head, peer=0x987e - 16*head;
                uint32_t set=XR_APU_BASE+0x20320, alt=XR_APU_BASE+0x2035c;
                unsigned packets=c1.ssl_packets;
                before_wake=pcm_frames;
                CHECK(xr_guest_store(&m,notify-2,2,0x2ac7)&&
                      xr_guest_store(&m,notify,2,fresh?0x8000:0x8001)&&
                      xr_guest_load(&m,peer,2,&v)&&v==0x0101&&
                      xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71));
                xr_sleep_ns(120000000);
                CHECK(!xr_apu_stream_step(apu)&&xr_apu_irq_pending(&m));
                CHECK(xr_guest_load(&m,notify-2,4,&v)&&v==(fresh?0x80002ac7u:0x01012ac7u));
                CHECK(xr_guest_load(&m,peer,2,&v)&&v==0x0101);
                CHECK(xr_apu_clock(apu,&c1)&&c1.ssl_packets==packets&&pcm_frames==before_wake);
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71)&&
                      !xr_apu_stream_step(apu)&&!xr_apu_irq_pending(&m));
                /* Only real new data may move the cursor and packet count. */
                CHECK(xr_guest_store(&m,head?set:alt,4,0)&&
                      xr_guest_store(&m,notify,2,0x8000)&&
                      xr_guest_store(&m,0xf000,4,0x0abb1c00+head)&&
                      xr_guest_store(&m,head?alt:set,4,0x4001));
                CHECK(xr_apu_stream_step(apu)==32&&pcm_pair[0]==0x1c00+(int)head&&pcm_pair[1]==0x0abb);
                CHECK(xr_apu_clock(apu,&c1)&&c1.ssl_packets==packets+1);
            }
            /* Driver already retired B. An IRQ may wake the refill DPC,
             * but must not write the notifier of a released descriptor. */
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x2035c,4,0)&&
                  xr_guest_store(&m,0x987e,2,0x8001)&&
                  xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71));
            xr_sleep_ns(120000000);
            CHECK(!xr_apu_stream_step(apu)&&xr_apu_irq_pending(&m)&&
                  xr_guest_load(&m,0x987e,2,&v)&&v==0x8001);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71)&&
                  !xr_apu_stream_step(apu)&&!xr_apu_irq_pending(&m));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20320,4,0x4001)&&
                  xr_apu_stream_step(apu)==32&&xr_apu_irq_pending(&m));
            /* The producer reached EOF. No interrupt, even if the same
             * handle is reused by another decoder during this silence. */
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71));
            source_id=0;
            xr_sleep_ns(120000000);
            CHECK(!xr_apu_stream_step(apu)&&!xr_apu_irq_pending(&m));
            source_id=8;
            CHECK(!xr_apu_stream_step(apu)&&!xr_apu_irq_pending(&m));
            CHECK(xr_apu_watch_ssl(apu,1,NULL));
            /* An active stereo stream stalled at A:0, offset 33, with one
             * segment in A and seven in B. Reach that offset through the
             * real pitch accumulator, then change the owned descriptor.
             * B spans exactly two periods and starts with a unique pair. */
            {
                const uint32_t good[]={0xf200,0x850040};
                const uint32_t replacement[][2]={
                    {0,0x850040},{XR_RAM_BYTES,0x850040},{XR_RAM_BYTES-4,0x850040},
                    {0xf200,0},{0xf200,0x850000},{0xf200,0x850021},{0xf200,0x850020},
                    {0xf200,0x010040} /* mono descriptor on a stereo voice */
                };
                const uint32_t alternate[]={
                    0xf300,0x850020,0xf380,0x850004,0xf390,0x850004,0xf3a0,0x850004,
                    0xf3b0,0x850004,0xf3c0,0x850008,0xf3e0,0x850008
                };
                CHECK(words(&m,0x9288,alternate,14)&&
                      xr_guest_store(&m,0xf300,4,0x43211234)&&
                      xr_guest_store(&m,0xf380,4,0x65452345));
                for(unsigned k=0;k<sizeof replacement/sizeof replacement[0];k++){
                    CHECK(words(&m,0x9280,good,2)&&
                          xr_guest_store(&m,0x986e,2,0x8000)&&xr_guest_store(&m,0x987e,2,0x8000)&&
                          xr_guest_store(&m,XR_APU_BASE+0x20320,4,0x5001)&&
                          xr_guest_store(&m,0x70fe,2,256));
                    CHECK(xr_apu_stream_step(apu)==32&&xr_guest_load(&m,0x70d8,4,&v)&&
                          (v&0xffffff)==33&&!xr_apu_irq_pending(&m));
                    CHECK(xr_guest_store(&m,0x70fe,2,0)&&
                          xr_guest_store(&m,XR_APU_BASE+0x2035c,4,0x5107)&&
                          words(&m,0x9280,replacement[k],2)&&xr_apu_clock(apu,&c0));
                    if(replacement[k][1]==0x010040){
                        /* Give a partially updated format a chance to settle.
                         * An unchanged descriptor must not block B forever. */
                        CHECK(!xr_apu_stream_step(apu)&&!xr_apu_irq_pending(&m));
                        xr_sleep_ns(120000000);
                    }
                    xr_apu_stream_set_sink(apu,pcm_reject);
                    CHECK(!xr_apu_stream_step(apu)&&!xr_apu_irq_pending(&m)&&
                          xr_guest_load(&m,0x986e,2,&v)&&v==0x8000&&
                          xr_apu_clock(apu,&c1)&&c1.ssl_packets==c0.ssl_packets);
                    xr_apu_stream_set_sink(apu,pcm_submit);
                    CHECK(xr_apu_stream_step(apu)==32&&pcm_pair[0]==0x1234&&pcm_pair[1]==0x4321);
                    CHECK(xr_guest_load(&m,0x986e,2,&v)&&v==0x101&&
                          xr_guest_load(&m,0x987e,2,&v)&&v==0x8000&&xr_apu_irq_pending(&m)&&
                          xr_apu_clock(apu,&c1)&&c1.ssl_packets==c0.ssl_packets+1);
                    /* Acknowledge A and retire its notifier before B finishes. */
                    CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71)&&
                          xr_guest_store(&m,0x986e,2,0x8000)&&!xr_apu_irq_pending(&m));
                    CHECK(xr_apu_stream_step(apu)==32&&pcm_pair[0]==0x2345&&pcm_pair[1]==0x6545);
                    CHECK(xr_guest_load(&m,0x986e,2,&v)&&v==0x8000&&
                          xr_guest_load(&m,0x987e,2,&v)&&v==0x101&&xr_apu_irq_pending(&m)&&
                          xr_apu_clock(apu,&c1)&&c1.ssl_packets==c0.ssl_packets+2);
                    CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71)&&
                          !xr_apu_stream_step(apu)&&!xr_apu_irq_pending(&m));
                }
            }
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20128,4,next_voice));
            xr_apu_tick(apu);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1100,4,0)&&xr_guest_store(&m,XR_APU_BASE+0x202f8,4,2));
            CHECK(xr_guest_load(&m,XR_APU_BASE+0x1304,4,&v)&&v==next_voice);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71)&&!xr_apu_irq_pending(&m));
            /* Bank change: a late descriptor write replays ACTIVE after
             * VOICE_OFF. The busy driver acknowledges the first trap but
             * leaves its stop flag set and both channels on the VP list. */
            {
                const uint32_t status=0x70d4, other=0x7354;
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x2054,4,0xffff)&&
                      xr_guest_store(&m,0x7084,4,0x5901e0e6)&&
                      xr_guest_store(&m,0x7304,4,0x5000e0c3));
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x20124,4,0x22000006)&&
                      xr_guest_store(&m,XR_APU_BASE+0x20124,4,0x22000001));
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x202f8,4,1)&&
                      xr_guest_store(&m,XR_APU_BASE+0x20320,4,0x102));
                CHECK(xr_guest_load(&m,status,4,&v)&&(v&0x200000));
                uint32_t stale=(uint32_t)v;
                CHECK(xr_apu_clock(apu,&c0)&&xr_guest_store(&m,XR_APU_BASE+0x20128,4,1));
                CHECK(xr_guest_load(&m,status,4,&v)&&!(v&0x200000));
                CHECK(xr_guest_store(&m,status,4,stale|0x40000)&&
                      xr_guest_store(&m,0x986e,2,0x8000));
                xr_apu_tick(apu);
                CHECK(xr_guest_load(&m,status,4,&v)&&v==((stale|0x40000)&~0x200000u));
                CHECK(xr_guest_load(&m,XR_APU_BASE+0x1304,4,&v)&&v==1&&xr_apu_irq_pending(&m));
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71)&&
                      xr_guest_store(&m,XR_APU_BASE+0x1100,4,0));
                xr_sleep_ns(9000000);
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x20128,4,6));
                xr_apu_tick(apu);
                CHECK(xr_guest_load(&m,XR_APU_BASE+0x1304,4,&v)&&v==6&&
                      xr_guest_load(&m,other,4,&v)&&!(v&0x200000));
                CHECK(xr_guest_store(&m,0x70fc,2,0xffff)&&
                      xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71)&&
                      xr_guest_store(&m,XR_APU_BASE+0x1100,4,0));
                xr_apu_tick(apu);
                CHECK(xr_apu_irq_pending(&m)&&xr_guest_load(&m,XR_APU_BASE+0x1304,4,&v)&&v==1);
                CHECK(xr_guest_load(&m,0x986e,2,&v)&&v==0x8000&&
                      xr_apu_clock(apu,&c1)&&c1.ssl_packets==c0.ssl_packets);
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71)&&
                      xr_guest_store(&m,XR_APU_BASE+0x1100,4,0)&&
                      xr_guest_store(&m,XR_APU_BASE+0x2054,4,0xffff));
                xr_sleep_ns(9000000);xr_apu_tick(apu);
                CHECK(!xr_apu_irq_pending(&m));
                /* A genuine restart before the next scan cancels the stop. */
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x20320,4,0)&&
                      xr_guest_store(&m,status,4,0)&&
                      xr_guest_store(&m,XR_APU_BASE+0x20124,4,0x22000001)&&
                      xr_guest_store(&m,XR_APU_BASE+0x20128,4,1)&&
                      xr_guest_store(&m,XR_APU_BASE+0x2054,4,0xffff)&&
                      xr_guest_store(&m,XR_APU_BASE+0x20124,4,0x22000001)&&
                      xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71));
                xr_apu_tick(apu);
                CHECK(!xr_apu_irq_pending(&m)&&xr_guest_load(&m,status,4,&v)&&(v&0x200000));
            }
            /* A persistent stream restarted by the guest at a slow cadence.
             * Four 40 ms banks per burst, each split over two SG entries.
             * Play two complete cycles, then interrupt after two banks.
             * Restarts must not replay PCM to match the update cadence.
             * Neither a rejected sink nor an explicit stop may advance audio. */
            CHECK(xr_guest_store(&m,0x7084,4,0x5981e0e6));
            for(unsigned pass=0;pass<4;pass++){
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x2054,4,0xffff)&&
                      xr_guest_store(&m,XR_APU_BASE+0x202f8,4,1)&&
                      xr_guest_store(&m,XR_APU_BASE+0x20124,4,0x22000001));
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x20320,4,0x102)&&
                      xr_guest_store(&m,XR_APU_BASE+0x2035c,4,0x302));
                CHECK(xr_apu_clock(apu,&c0));
                continuous=true;
                unsigned banks=0;
                for(unsigned i=0;i<(pass<2?240u:120u);i++){
                    if(xr_apu_stream_step(apu)!=32||pcm_pair[0]!=0x2000||pcm_pair[1]!=-0x2000){
                        continuous=false;break;
                    }
                    if(!xr_apu_clock(apu,&c1)){continuous=false;break;}
                    if(banks!=c1.ssl_packets-c0.ssl_packets){
                        banks=c1.ssl_packets-c0.ssl_packets;
                        if(banks<=2&&!xr_guest_store(&m,XR_APU_BASE+(banks==1?0x20320:0x2035c),
                                                     4,banks==1?0x502:0x702))continuous=false;
                    }
                }
                CHECK(continuous);
                if(pass<2){
                    CHECK(banks==4&&c1.ssl_burst_periods==c0.ssl_burst_periods);
                }else{
                    CHECK(banks==2&&c1.ssl_burst_periods==c0.ssl_burst_periods);
                    xr_apu_stream_set_sink(apu,pcm_reject);
                    CHECK(!xr_apu_stream_step(apu)&&xr_apu_clock(apu,&c0)&&
                          c1.ssl_packets==c0.ssl_packets&&c1.ssl_burst_periods==c0.ssl_burst_periods);
                    xr_apu_stream_set_sink(apu,pcm_submit);
                }
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x20128,4,1)&&!xr_apu_stream_step(apu));
                if(pass<3)xr_sleep_ns(440000000);
            }
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20320,4,0)&&
                  xr_guest_store(&m,XR_APU_BASE+0x2035c,4,0)&&
                  xr_guest_store(&m,XR_APU_BASE+0x2054,4,0xffff)&&
                  xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71));
            /* Release counts are guest-visible and stop only after the voice
             * unlocks; no PCM packet success is fabricated. */
            CHECK(xr_guest_store(&m,0x7154,4,0x00200000));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x202f8,4,2));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x2036c,4,1));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20318,4,1));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x202fc,4,1));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x2012c,4,2)&&xr_guest_load(&m,XR_APU_BASE+0x2012c,4,&v)&&v==2);
            CHECK(xr_guest_load(&m,0x7134,4,&v)&&v==0x00100010);
            CHECK(xr_guest_load(&m,0x7154,4,&v)&&(v&0xff200000)==0x66200000);
            xr_sleep_ns(16000000);xr_apu_tick(apu);
            CHECK(xr_guest_load(&m,0x7134,4,&v)&&v==0x00100010);
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x202fc,4,0));xr_sleep_ns(16000000);xr_apu_tick(apu);
            CHECK(xr_guest_load(&m,0x7154,4,&v)&&!(v&0x200000));
            CHECK(xr_guest_load(&m,0x98ae,2,&v)&&v==0x0101);
            CHECK(!xr_guest_store(&m,XR_APU_BASE+0x2012c,4,0xffff));
            /* Static S16 (observed format) and Xbox ADPCM (container=2)
             * share sample-index timing, including pause/loop and notifier. */
            for(unsigned type=0;type<2;type++){
                uint32_t h=3+type,va=0x7000+128*h,notify=0x9800+16*(2+4*h)+14;
                uint32_t fmt=type?0x9000e0c3u:0x5000e0c3u;
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71)&&xr_guest_store(&m,XR_APU_BASE+0x1100,4,0));
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x2054,4,0xffff));
                CHECK(xr_guest_store(&m,va+4,4,fmt)&&xr_guest_store(&m,va+0x5c,4,9599)&&xr_guest_store(&m,va+0x7c,4,0));
                CHECK(xr_guest_store(&m,notify,2,0x8000));
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x20120,4,0x10000)&&xr_guest_store(&m,XR_APU_BASE+0x20124,4,0x22000000|h));
                CHECK(xr_guest_load(&m,va+0x54,4,&v)&&(v&0x200000));
                xr_sleep_ns(10000000);xr_apu_tick(apu);
                CHECK(xr_guest_load(&m,va+0x58,4,&v)&&(v&0xffffff)>0&&(v&0xffffff)<9599);
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x20140,4,0x40000|h));
                CHECK(xr_guest_load(&m,va+0x58,4,&v));uint32_t paused=(uint32_t)v;
                xr_sleep_ns(10000000);xr_apu_tick(apu);
                CHECK(xr_guest_load(&m,va+0x58,4,&v)&&v==paused);
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x20140,4,h));
                xr_sleep_ns(220000000);xr_apu_tick(apu);
                CHECK(xr_guest_load(&m,va+0x58,4,&v)&&(v&0xffffff)==9599);
                CHECK(xr_guest_load(&m,va+0x54,4,&v)&&!(v&0x200000));
                CHECK(xr_guest_load(&m,notify,2,&v)&&v==0x0101&&xr_apu_irq_pending(&m));
                /* An unrelated PIO method races the ISR before it can read
             * the latched idle handle. Acknowledge first, then read. */
            CHECK(xr_guest_load(&m,XR_APU_BASE+0x1000,4,&v)&&(v&0x10));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x202f8,4,2));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x202fc,4,0));
            CHECK(xr_guest_load(&m,XR_APU_BASE+0x1300,4,&v)&&v==0x8000);
                CHECK(xr_guest_load(&m,XR_APU_BASE+0x1304,4,&v)&&v==h);
            }
            /* A static VP voice crosses two non-contiguous scatter pages.
             * Both channels and the sign must survive the stereo mix. */
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x2030,4,0xa100));
            CHECK(xr_guest_store(&m,0xa100,4,0xc000)&&xr_guest_store(&m,0xa108,4,0xe000));
            CHECK(xr_guest_store(&m,0xcffe,2,0x1234)&&xr_guest_store(&m,0xe000,2,0xedcc));
            CHECK(xr_guest_store(&m,0xe002,2,0x0200)&&xr_guest_store(&m,0xe004,2,0xfe00));
            for(unsigned stereo=0;stereo<=1;stereo++){
                unsigned h=6+stereo,va=0x7000+128*h;
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71)&&xr_guest_store(&m,XR_APU_BASE+0x1100,4,0));
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x2054,4,0xffff));
                CHECK(xr_guest_store(&m,va+4,4,stereo?0x5801e0c3:0x5000e0c3));
                CHECK(xr_guest_store(&m,va+0x20,4,4094)&&xr_guest_store(&m,va+0x60,4,0));
                CHECK(xr_guest_store(&m,va+0x5c,4,31)&&xr_guest_store(&m,va+0x7c,4,0));
                pcm_frames=0;memset(pcm_pair,0,sizeof pcm_pair);
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x20120,4,0x10000)&&xr_guest_store(&m,XR_APU_BASE+0x20124,4,0x22000000|h));
                xr_sleep_ns(5000000);xr_apu_tick(apu);
                CHECK(pcm_frames==32&&pcm_pair[0]==0x1234&&pcm_pair[1]==(stereo?-0x1234:0x1234));
                CHECK(pcm_pair[2]==(stereo?512:-0x1234)&&pcm_pair[3]==(stereo?-512:-0x1234));
                CHECK(xr_guest_load(&m,va+0x54,4,&v)&&!(v&0x200000));
            }
            pcm_frames=0;pcm_first=0;
            /* A half-rate mono bank spans disjoint physical pages. Every
             * Q21 source index must be used twice in the VP block. */
            {
                const unsigned h=8,va=0x7400,notify=0x9a2e;
                bool ok=true;
                for(unsigned i=0;i<16;i++){
                    uint32_t address=i<8?0xcff0+2*i:0xe000+2*(i-8);
                    if(!xr_guest_store(&m,address,2,(uint16_t)(i*4000-30000)))ok=false;
                }
                CHECK(ok);
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x2054,4,0xffff)&&
                      xr_guest_store(&m,XR_APU_BASE+0x202f8,4,h));
                CHECK(xr_guest_store(&m,va+4,4,0x5000e0cb)&&xr_guest_store(&m,va+0x20,4,4080)&&
                      xr_guest_store(&m,va+0x5c,4,15)&&xr_guest_store(&m,va+0x7c,4,0xf0000000));
                xr_apu_stream_set_sink(apu,pcm_capture);
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x20124,4,0x22000000|h));
                xr_sleep_ns(5000000);xr_apu_tick(apu);
                for(int j=0;j<64;j++)if(pcm_block[j]!=j/4*4000-30000)ok=false;
                CHECK(ok&&xr_guest_load(&m,va+0x54,4,&v)&&!(v&0x200000));

                /* Opposite full-scale ramps exercise signed SSL interpolation.
                 * Rejecting the mix leaves bank A intact. */
                for(unsigned i=0;i<16;i++)
                    if(!xr_guest_store(&m,0xe000+4*i,4,i&1?0x7fff8000:0x80007fff))ok=false;
                CHECK(ok&&xr_guest_store(&m,va+4,4,0x59810000)&&
                      xr_guest_store(&m,0x9000,4,0xe000)&&xr_guest_store(&m,0x9004,4,0x850010));
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x2054,4,0xffff)&&
                      xr_guest_store(&m,XR_APU_BASE+0x20124,4,0x22000000|h)&&
                      xr_guest_store(&m,XR_APU_BASE+0x20320,4,1)&&xr_guest_store(&m,notify,2,0x8000));
                xr_apu_stream_set_sink(apu,pcm_reject);
                CHECK(!xr_apu_stream_step(apu)&&xr_guest_load(&m,notify,2,&v)&&v==0x8000);
                xr_apu_stream_set_sink(apu,pcm_capture);
                CHECK(xr_apu_stream_step(apu)==32&&xr_guest_load(&m,notify,2,&v)&&v==0x0101);
                for(unsigned j=0;j<32;j++){
                    int left=j&2?-32768:32767,right=-1-left;
                    if((j&1)&&j<31){left=j&2?-1:0;right=-1-left;}
                    if(pcm_block[2*j]!=left||pcm_block[2*j+1]!=right)ok=false;
                }
                CHECK(ok&&!xr_apu_stream_step(apu));
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x20128,4,h));
                xr_apu_stream_set_sink(apu,pcm_submit);
            }
            /* Two ADPCM blocks at 4x pitch produce one 32-frame VP period.
             * The first header starts on the last word of the first SGE,
             * followed by a physically disjoint page. Compare all samples,
             * including the second predictor and the guest-visible EBO. */
            for(unsigned ch=1;ch<=2;ch++){
                unsigned h=8+ch,va=0x7000+128*h;
                uint8_t data[144];
                int16_t ref[256];
                for(unsigned j=0;j<sizeof data;j++)data[j]=(uint8_t)(9+37*j);
                CHECK(xr_apu_decode_adpcm(data,36*ch,ch,ref,64*ch)&&
                      xr_apu_decode_adpcm(data+36*ch,36*ch,ch,ref+64*ch,64*ch));
                CHECK(xr_memory_ram_write(&m,0xcffc,data,4)&&
                      xr_memory_ram_write(&m,0xe000,data+4,72*ch-4));
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71)&&
                      xr_guest_store(&m,XR_APU_BASE+0x1100,4,0)&&
                      xr_guest_store(&m,XR_APU_BASE+0x2054,4,0xffff));
                CHECK(xr_guest_store(&m,va+4,4,ch==1?0x9000e0c3u:0x9801e0c3u)&&
                      xr_guest_store(&m,va+0x20,4,4092)&&xr_guest_store(&m,va+0x60,4,0)&&
                      xr_guest_store(&m,va+0x5c,4,127)&&xr_guest_store(&m,va+0x7c,4,0x20000000));
                memset(pcm_block,0,sizeof pcm_block);
                xr_apu_stream_set_sink(apu,pcm_capture);
                CHECK(xr_guest_store(&m,XR_APU_BASE+0x20120,4,0x10000)&&
                      xr_guest_store(&m,XR_APU_BASE+0x20124,4,0x22000000|h));
                xr_sleep_ns(5000000);xr_apu_tick(apu);
                bool ok=pcm_block[0]!=0;
                for(unsigned j=0;j<32;j++){
                    if(pcm_block[2*j]!=ref[4*j*ch]||
                       pcm_block[2*j+1]!=ref[4*j*ch+ch-1])ok=false;
                }
                CHECK(ok&&xr_guest_load(&m,va+0x58,4,&v)&&(v&0xffffff)==127);
                CHECK(xr_guest_load(&m,va+0x54,4,&v)&&!(v&0x200000));
            }
            /* An unmapped tail page must not leak the last decoded block.
             * The voice clock still reaches EBO and clears ACTIVE. */
            xr_apu_stream_set_sink(apu,pcm_submit);
            pcm_frames=0;
            CHECK(xr_guest_store(&m,0xa108,4,0)&&xr_guest_store(&m,XR_APU_BASE+0x2054,4,0xffff));
            CHECK(xr_guest_store(&m,0x7584,4,0x9000e0c3)&&xr_guest_store(&m,0x75a0,4,4092)&&
                  xr_guest_store(&m,0x75dc,4,31)&&xr_guest_store(&m,0x75fc,4,0));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20124,4,0x2200000b));
            xr_sleep_ns(5000000);xr_apu_tick(apu);
            CHECK(!pcm_frames&&xr_guest_load(&m,0x75d4,4,&v)&&!(v&0x200000));
            CHECK(xr_guest_store(&m,0xa108,4,0xe000));
            /* Looping ADPCM must never emit a premature completion. */
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x1000,4,0x71)&&xr_guest_store(&m,XR_APU_BASE+0x1100,4,0));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x2054,4,0xffff));
            CHECK(xr_guest_store(&m,0x7284,4,0x9200e0c3)&&xr_guest_store(&m,0x72dc,4,127)&&xr_guest_store(&m,0x72a4,4,64)&&xr_guest_store(&m,0x72fc,4,0));
            CHECK(xr_guest_store(&m,0x996e,2,0x8000));
            CHECK(xr_guest_store(&m,XR_APU_BASE+0x20120,4,0x10000)&&xr_guest_store(&m,XR_APU_BASE+0x20124,4,0x22000005));
            xr_sleep_ns(10000000);xr_apu_tick(apu);
            CHECK(xr_guest_load(&m,0x72d4,4,&v)&&(v&0x200000));
            CHECK(xr_guest_load(&m,0x72d8,4,&v)&&(v&0xffffff)>=64&&(v&0xffffff)<=127);
            CHECK(xr_guest_load(&m,0x996e,2,&v)&&v==0x8000);
            xr_apu_mmio_destroy(apu);CHECK(!xr_guest_load(&m,XR_APU_BASE+0x1100,1,&v));
        }
        /* The preceding looping ADPCM voice now produces real audio.
         * Count AC97 submissions independently of the MCPX sink. */
        pcm_frames=0;pcm_first=0;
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
    if(WHBMountSdCard()){char path[256];snprintf(path,sizeof path,"%s/xr-core-file.bin",WHBGetSdCardMountPath());FILE *f=xr_file_open(path,"wb+");CHECK(f!=NULL);if(f){uint8_t a[4]={1,2,3,4},b[4]={0};size_t done=0;CHECK(xr_file_write(f,a,4,&done)&&done==4);CHECK(xr_file_seek(f,0,SEEK_SET));CHECK(xr_file_read(f,b,4,&done)&&done==4&&!memcmp(a,b,4));CHECK(xr_file_close(f));}snprintf(path,sizeof path,"%s/xr-core-report.txt",WHBGetSdCardMountPath());f=fopen(path,"w");if(f){fprintf(f,"checks=%u\nfail=%u\nram_ready=%d\n",checks,fail,ready);if(fail){
        fprintf(f,"first_failure_line=%u\nfailure_lines=",failure_lines[0]);
        for(unsigned i=0;i<fail&&i<32;i++)fprintf(f,"%s%u",i?",":"",failure_lines[i]);
        fprintf(f,"\nlate_periods=%u accepted=%u paced=%u late=%u\n",late_periods,late_accept,late_paced,late_events);
    }fclose(f);}WHBUnmountSdCard();}
    WHBProcShutdown();return fail?1:0;
}
