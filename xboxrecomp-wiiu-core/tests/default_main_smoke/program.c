#include "xr_default_main.h"
#include "xr_pb_exec.h"
#include "recomp_types.h"
#include "apu_xaudio2.h"
#include <stdatomic.h>
#include <coreinit/core.h>
#include "xr_telemetry.h"
#include "xr_kernel_data.h"
/* Original contract fixture. No main, no generated game code, no game assets. */
static atomic_uint samples,mode_checks;
static atomic_bool wrong_main_core;
static HalMode mode(void *unused){
    (void)unused;unsigned n=atomic_load(&samples);return n==1?HAL_TWO_PLAYER:HAL_SINGLE;
}
static void input(const HalInputSnapshot *snapshot,HalFramePlan plan,HalTouchEvent touch,void *unused){
    (void)snapshot;(void)unused;
    if(OSGetCoreId()!=1||OSGetThreadAffinity(OSGetCurrentThread())!=OS_THREAD_ATTRIB_AFFINITY_CPU1)atomic_store(&wrong_main_core,true);
    unsigned n=atomic_fetch_add(&samples,1);
    if(n==1&&plan.tv_view==HAL_VIEW_PRIMARY&&plan.drc_view==HAL_VIEW_SECOND_PLAYER&&plan.player1==HAL_PAD_KPAD&&plan.player2==HAL_PAD_VPAD&&
       !plan.overlay&&!plan.overlay_touch&&!plan.auxiliary_view&&!touch.active)atomic_fetch_or(&mode_checks,1u);
    if(n>=2&&plan.drc_view==HAL_VIEW_AUXILIARY&&plan.overlay&&plan.overlay_touch&&plan.player1==HAL_PAD_VPAD)atomic_fetch_or(&mode_checks,2u);
}
/* A deliberately CPU-bound registered guest function, not a sleep loop.
 * The last ICALL is a thunk; heartbeat must still show this guest VA. */
static bool spin(XrGuestThread *thread,void *unused){
    (void)unused;
    if(OSGetCoreId()!=2||OSGetThreadAffinity(OSGetCurrentThread())!=OS_THREAD_ATTRIB_AFFINITY_CPU2)return false;
    PUSH32(g_esp,0x11044);RECOMP_ICALL(0xfe000000u+127*4);
    xr_telemetry_note("guest_spin=begin core=%u",OSGetCoreId());
    unsigned before=atomic_load(&samples);
    uint32_t tick=xr_kernel_data_address(thread->memory,156);
    uint32_t *word=(uint32_t *)(void *)(thread->memory->ram+tick);
    uint32_t old=__builtin_bswap32(__atomic_load_n(word,__ATOMIC_RELAXED));
    uint64_t start=xr_monotonic_ns();
    while(!xr_default_stop_requested()&&xr_monotonic_ns()-start<UINT64_C(2300000000)){
        atomic_signal_fence(memory_order_seq_cst);
    }
    unsigned advanced=atomic_load(&samples)-before;
    xr_telemetry_note("guest_spin=end frames_advanced=%u",advanced);
    uint32_t now=__builtin_bswap32(__atomic_load_n(word,__ATOMIC_RELAXED));
    bool ticking=old&&now&&(uint32_t)(now-old)>1000&&(uint32_t)(now-old)<5000;
    xr_telemetry_note("tick_clock_probe ok=%u before=%u after=%u delta=%u",ticking,old,now,now-old);
    g_esp+=4;return ticking&&advanced>30&&!atomic_load(&wrong_main_core)&&!xr_default_stop_requested();
}
static bool tls_child(XrGuestThread *thread,void *unused){
    (void)unused;
    uint32_t slot=MEM_READ32(g_fs_base+4)+MEM_READ32(0x120d0)*4;
    uint32_t data=MEM_READ32(slot);
    bool ok=slot==thread->tls&&MEM_READ32(thread->kthread+0x28)==slot&&
        data==slot+4&&MEM_READ32(data+4)==0xabcdef01&&MEM_READ32(data+8)==0;
    if(ok){MEM_WRITE32(data+8,5);ok=MEM_READ32(data+8)==5;}
    MEM_WRITE32(0x120dc,ok?1:0);
    xr_telemetry_note("tls_child_probe ok=%u slot=%08x data=%08x",ok,slot,data);
    g_esp+=12;return ok;
}
static bool entry(XrGuestThread *thread,void *unused){
    (void)unused;uint64_t token=0;
    if(xr_guest_current(OS_THREAD_SPECIFIC_10)!=thread||g_ebp!=thread->tls||g_esp+4!=g_ebp||MEM32(g_esp)!=XR_ENTRY_RETURN_SENTINEL)return false;
    if(!xr_guest_load(thread->memory,0x12000,4,&token)||token!=0xfe0001fcu)return false;
    uint64_t tls=0;if(!xr_guest_load(thread->memory,thread->tls+8,4,&tls)||tls!=0xabcdef01u)return false;
    uint32_t slot=MEM_READ32(g_fs_base+4)+MEM_READ32(0x120d0)*4;
    uint32_t data=MEM_READ32(slot);if(slot!=thread->tls||data!=slot+4)return false;
    MEM_WRITE32(data+8,0x1234);
    uint32_t child_args[]={0x120d4,0,65536,thread->tls_block_bytes,0,0,0,0,0,0x11044};
    for(unsigned i=10;i;i--)PUSH32(g_esp,child_args[i-1]);PUSH32(g_esp,0x11004);
    RECOMP_ICALL(0xfe000000u+255*4);if(g_eax)return false;
    XrNt *nt=xr_recomp_current()->imports->nt;int64_t timeout=-10000000;
    XrHandle child=MEM_READ32(0x120d4);
    if(xr_nt_wait(nt,child,&timeout)||xr_nt_close(nt,child)||MEM_READ32(0x120dc)!=1||MEM_READ32(data+8)!=0x1234)return false;
    xr_telemetry_note("tls_parent_probe ok=1 slot=%08x data=%08x",slot,data);
    PUSH32(g_esp,0x11004);RECOMP_ICALL((uint32_t)token);
    if(!g_eax&&!g_edx)return false;
    /* Two original VFS checks: a real test fixture and an absent path. */
    const char path[]="D:\\default.xbe";memcpy(XBOX_PTR_BYTES(0x12020,sizeof path),path,sizeof path);
    MEM16(0x12040)=sizeof path-1;MEM16(0x12042)=sizeof path;MEM32(0x12044)=0x12020;
    MEM32(0x12050)=0;MEM32(0x12054)=0x12040;MEM32(0x12058)=0;
    uint32_t args[]={0x12068,0x80000000,0x12050,0x12060,1,0x20};
    for(unsigned i=6;i;i--){PUSH32(g_esp,args[i-1]);}PUSH32(g_esp,0x11004);
    RECOMP_ICALL(0xfe000000u+202*4);if(g_eax)return false;
    PUSH32(g_esp,MEM32(0x12068));PUSH32(g_esp,0x11004);RECOMP_ICALL(0xfe000000u+187*4);if(g_eax)return false;
    const char missing[]="D:\\telemetry-missing";memcpy(XBOX_PTR_BYTES(0x12020,sizeof missing),missing,sizeof missing);
    MEM16(0x12040)=sizeof missing-1;MEM16(0x12042)=sizeof missing;
    uint32_t create[]={0x12068,0x80000000,0x12050,0x12060,0,0,1,1,0x20};
    for(unsigned i=9;i;i--){PUSH32(g_esp,create[i-1]);}PUSH32(g_esp,0x11004);
    RECOMP_ICALL(0xfe000000u+190*4);if(g_eax!=XR_NT_NAME_NOT_FOUND)return false;
    /* Open the virtual raw device, then repeat a thunk more than the old
     * first-occurrence limit. No production image is used. */
    const char disk[]="\\Device\\Harddisk0\\partition0";
    memcpy(XBOX_PTR_BYTES(0x12020,sizeof disk),disk,sizeof disk);
    MEM16(0x12040)=sizeof disk-1;MEM16(0x12042)=sizeof disk;
    args[1]=0x80100000;args[4]=3;args[5]=0x10;
    for(unsigned i=6;i;i--){PUSH32(g_esp,args[i-1]);}PUSH32(g_esp,0x11004);
    RECOMP_ICALL(0xfe000000u+202*4);if(g_eax)return false;
    uint32_t h=MEM32(0x12068);
    MEM32(0x12080)=0x800;MEM32(0x12084)=0;
    uint32_t read_args[]={h,0,0,0,0x12060,0x12200,512,0x12080};
    for(unsigned i=8;i;i--){PUSH32(g_esp,read_args[i-1]);}PUSH32(g_esp,0x11004);
    RECOMP_ICALL(0xfe000000u+219*4);
    if(g_eax||MEM32(0x12060)||MEM32(0x12064)!=512||memcmp(XBOX_PTR_BYTES(0x12200,16),"****PARTINFO****",16))return false;
    PUSH32(g_esp,h);PUSH32(g_esp,0x11004);RECOMP_ICALL(0xfe000000u+187*4);if(g_eax)return false;
    uint32_t boot=MEM_READ32(0xfd000000);if(boot!=0x02a000a3u)return false;
    xr_telemetry_note("mmio_probe nv2a_boot=%08x",boot);
    for(unsigned i=0;i<25;i++){PUSH32(g_esp,0x11004);RECOMP_ICALL(0xfe000000u+127*4);}
    for(unsigned i=0;i<2;i++)recomp_unimpl("synthetic telemetry probe",0x11020);
    uint32_t dma=0;if(!xr_pages_alloc(thread->pages,0,4096,4096,false,&dma,NULL))return false;
    const uint32_t commands[]={
        (1u<<18)|0x200,640u<<16,(1u<<18)|0x204,480u<<16,(1u<<18)|0x208,0x20,
        (1u<<18)|0x20c,2560,(1u<<18)|0x210,0x10000,
        (1u<<18)|0x1d90,0xff28506f,(1u<<18)|0x1d94,0xf0,
        (1u<<18)|0x12c,0,(1u<<18)|0x130,0};
    bool ok=true;for(unsigned i=0;i<sizeof commands/sizeof commands[0];i++)ok=ok&&xr_guest_store(thread->memory,dma+4*i,4,commands[i]);
    /* Submit the same independent packet stream via the actual USER doorbell. */
    MEM_WRITE32(0xfd700100,2);MEM_WRITE32(0xfd700104,4095);MEM_WRITE32(0xfd700108,dma);
    MEM_WRITE32(0xfd00322c,0x10);MEM_WRITE32(0xfd003244,0);
    MEM_WRITE32(0xfd003200,1);MEM_WRITE32(0xfd003204,0x100);MEM_WRITE32(0xfd003220,1);MEM_WRITE32(0xfd003250,1);
    MEM_WRITE32(0xfd800040,sizeof commands);
    uint32_t get=MEM_READ32(0xfd800044);ok=ok&&get==sizeof commands&&!xr_pb_faulted();
    xr_telemetry_note("nv2a_doorbell_probe ok=%u get=%u put=%u",ok,get,(unsigned)sizeof commands);
    xr_pages_free(thread->pages,dma,false);
    int16_t silence[64]={0};ok=ok&&xa2_submit_samples(silence,32);xa2_expect_drain();
    uint64_t start=xr_monotonic_ns();
    while(atomic_load(&mode_checks)!=3&&!xr_default_stop_requested()&&xr_monotonic_ns()-start<UINT64_C(2000000000))xr_sleep_ns(1000000);
    ok=ok&&atomic_load(&mode_checks)==3;
    PUSH32(g_esp,0x11004);
    ok=ok&&xr_recomp_try_icall(0x11040);
    g_esp+=4;return ok;
}
static bool register_functions(const XrXbeImage *image,XrIcallTable *table){
    return image->entry==0x11000&&xr_icall_add(table,0x11000,entry,NULL)&&xr_icall_add(table,0x11040,spin,NULL)&&xr_icall_add(table,0x11044,tls_child,NULL);
}
const XrDefaultProgram xr_default_program={
    .app_relative="wiiu/apps/xr-default-smoke",
    .xbe_path="D:\\default.xbe",
    .function_capacity=3,.viewport_width=640,.viewport_height=480,
    .register_functions=register_functions,.mode=mode,.input=input
};
