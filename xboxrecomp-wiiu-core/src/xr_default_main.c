#include "xr_default_main.h"
#include "xr_game_hle.h"
extern bool game_hle_hooks(void) __attribute__((weak));
#include "xr_boot.h"
#include "xr_lan.h"
#include <whb/log.h>
#include <coreinit/debug.h>
#include "xr_kernel_data.h"
#include "xr_telemetry.h"
#include "xr_profile.h"
#include "xr_hot.h"
#include <coreinit/time.h>
#include "recomp_types.h"
#include "xr_pb_exec.h"
#include "xr_ohci.h"
#include "xr_nvnet.h"
#include "xr_apu_mmio.h"
#include "xr_ac97.h"
#include "xr_worker_lifecycle.h"
#include "hal/xboxrecomp_adapter.h"
#include "hal/pvideo.h"
#include "hal/audio_ax.h"
#include "xr_pvideo.h"
#include "apu_xaudio2.h"
#include <whb/proc.h>
#include <whb/sdcard.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <coreinit/core.h>

static const uint8_t *texture_span(void *ctx,uint32_t address,size_t n){
    if(address>=XR_KERNEL_DATA_BASE||n>XR_KERNEL_DATA_BASE-address)return NULL;
    return xr_ram_read_span(ctx,address,n);
}
static atomic_bool stop_requested,guest_done;
bool xr_default_stop_requested(void){return atomic_load_explicit(&stop_requested,memory_order_acquire);}
/* Feed AX from a host worker. A presentation can span many VP periods.
 * Only the main thread updates the interval profiler. */
typedef struct {
    XrApuMmio *apu;
    XrAc97 *ac97;
    atomic_uint ticks;
} AudioJob;

static void audio_tick(AudioJob *j){
    OSTime start=OSGetSystemTime();
    xr_apu_tick(j->apu);
    xr_ac97_tick(j->ac97);
    hal_xr_audio_pump();
    xr_lan_audio();
    atomic_fetch_add_explicit(&j->ticks,(unsigned)(OSGetSystemTime()-start),memory_order_relaxed);
}

static int audio_run(void *arg){
    while(!xr_default_stop_requested()){
        audio_tick(arg);
        xr_sleep_ns(2000000);
    }
    return 0;
}

typedef struct {XrXbeImage *image;XrImports *imports;XrIcallTable *calls;} GuestJob;
static int guest_run(void *arg){
    GuestJob *j=arg;CPUContext cpu={0};XrGuestThread *t=&j->image->initial_thread;
    int status=1;
    if(xr_recomp_attach(&cpu,t,j->imports,j->calls)){
        xr_telemetry_note("guest_thread=attached guest_slot=10 cpu_slot=11 fs=%08x core=%u affinity=%x",t->fs,OSGetCoreId(),OSGetThreadAffinity(OSGetCurrentThread()));
        uint32_t exit_status=0;
        if(xr_recomp_run_entry(j->image->entry,NULL,0,&exit_status)){
            status=(int)exit_status;
            if(exit_status==0xc0000005u){atomic_store_explicit(&stop_requested,true,memory_order_release);xr_nt_request_shutdown(j->imports->nt);}
            /* Returning from the initial thread does not mean all guest
               threads exited. Keep its context alive while workers drain. */
            xr_telemetry_note("guest_root=returned status=%u",exit_status);
            if(!xr_nt_shutdown_pending(j->imports->nt)&&exit_status!=0xc0000005u){
                xr_telemetry_note("guest_workers=draining");
                if(!xr_recomp_drain_workers(xr_default_stop_requested)||!xr_recomp_shutdown_notifications())status=1;
                xr_telemetry_note("guest_workers=drained");
            }
        }
        if(!xr_recomp_detach(&cpu))status=1;
    }else xr_telemetry_note("error=guest_attach");
    xr_telemetry_note("guest_thread=finished status=%d",status);
    atomic_store_explicit(&guest_done,true,memory_order_release);return status;
}
static void note(FILE *f,const char *format,...){
    if(!f)return;
    char line[2048];va_list args;va_start(args,format);vsnprintf(line,sizeof line,format,args);va_end(args);xr_telemetry_note("%s",line);xr_boot_checkpoint();
}
static void whb_startup_message(const char *msg){
    if(msg)xr_telemetry_note("telemetry=boot whb=%s",msg);
    xr_boot_checkpoint();
}
static void heap_snapshot(FILE *log,const char *when){
    for(unsigned i=0;i<2;i++){
        HalGX2HeapInfo info=hal_gx2_heap_info(i!=0);
        if(info.free_bytes==UINT32_MAX||info.largest==UINT32_MAX)
            note(log,"telemetry=boot_heap stage=%s heap=MEM%u tag=%08x known=0 free_bytes=unknown largest_4096=unknown",
                 when,i+1,info.tag);
        else
            note(log,"telemetry=boot_heap stage=%s heap=MEM%u tag=%08x known=1 free_bytes=%u largest_4096=%u",
                 when,i+1,info.tag,info.free_bytes,info.largest);
    }
}
static bool join_path(char *out,size_t cap,const char *a,const char *b){
    if(!a||!*a||!b||!*b)return false;
    int n=snprintf(out,cap,"%s%s%s",a,a[strlen(a)-1]=='/'?"":"/",b);
    return n>=0&&(size_t)n<cap;
}
static bool relative(const char *p){
    if(!p||!*p||*p=='/'||strchr(p,'\\')||strchr(p,':'))return false;
    while(*p){size_t n=strcspn(p,"/");if(!n||(n==1&&p[0]=='.')||(n==2&&p[0]=='.'&&p[1]=='.'))return false;p+=n;if(*p)p++;}
    return true;
}
extern uint32_t xr_sample_thread_target(void);
static void sample_busy(bool publish){
    static uint32_t target[64];
    static unsigned count;
    uint32_t va=count<64?xr_sample_thread_target():0;
    if(va&&count<64)target[count++]=va;
    if(!publish||!count)return;
    unsigned best=0;
    uint32_t top=0;
    for(unsigned i=0;i<count;i++){
        unsigned n=1;
        for(unsigned j=i+1;j<count;j++)n+=target[i]==target[j];
        if(n>best){best=n;top=target[i];}
    }
    xr_telemetry_note("telemetry=dispatch_sample va=%08x hits=%u active=%u",top,best,count);
    count=0;
}
int main(int argc,char **argv){
    (void)argc;(void)argv;const XrDefaultProgram *p=&xr_default_program;
    XrMemory memory={0};XrXbeImage image={0};XrNt *nt=NULL;XrIcallTable *calls=NULL;NV2AState *gpu=NULL;XrOhci *ohci=NULL;XrNvNet *nic=NULL;XrApuMmio *apu=NULL;XrAc97 *ac97=NULL;XrThread *worker=NULL,*audio_worker=NULL;AudioJob audio={0};
    WHBGfxShaderGroup shader={0};bool mounted=false,gx=false,input=false,ax=false,shader_ok=false,exec=false,backend=false;
    FILE *log=NULL,*file=NULL;int result=1,guest_status=1;unsigned frames=0,presented=0;
    char root[512],path[512],log_path[512];
    atomic_store(&stop_requested,false);atomic_store(&guest_done,false);
    OSReport("xr boot main.enter\n");
    WHBProcInit();
    OSReport("xr boot sd.mount\n");
    if(!WHBMountSdCard()){OSReport("xr boot sd.mount failed\n");goto cleanup;}
    mounted=true;
    const char *sd=WHBGetSdCardMountPath();
    if(!relative(p->app_relative)||!join_path(root,sizeof root,sd,p->app_relative)||!join_path(log_path,sizeof log_path,root,"xr-default-main.log"))goto cleanup;
    log=fopen(log_path,"w");
    if(!xr_boot_log_start(log)){OSReport("xr boot log open/write failed %s\n",log_path);goto cleanup;}
    fprintf(log,"telemetry=boot stage=sd.mounted mount=%s path=%s\n",sd,log_path);
    fflush(log);
    if(!xr_telemetry_begin(log)){
        fputs("telemetry=boot stage=telemetry.failed\n",log);fflush(log);goto cleanup;
    }
    if(join_path(path,sizeof path,root,"debug-ip.txt"))xr_telemetry_lan(path);
    xr_boot_stage("telemetry.ready");
    heap_snapshot(log,"before_ram");
    note(log,"sd=1 app=%s",root);
    /* Reserve CPU1 for the owner of GX2, input/audio and heartbeat. */
    if(!OSSetThreadAffinity(OSGetCurrentThread(),OS_THREAD_ATTRIB_AFFINITY_CPU1)){
        note(log,"error=main_affinity");goto cleanup;
    }
    note(log,"main_thread=ready core=%u affinity=%x",OSGetCoreId(),OSGetThreadAffinity(OSGetCurrentThread()));
    if(!p->register_functions||!p->function_capacity||!p->xbe_path||!p->viewport_width||!p->viewport_height){note(log,"error=program_contract");goto cleanup;}
    xr_boot_stage("vfs.begin");
    nt=xr_nt_create_app_mounts(root);
    if(!nt||xr_nt_path(nt,p->xbe_path,path,sizeof path,false)!=XR_NT_OK){note(log,"error=vfs");goto cleanup;}
    xr_boot_stage("guest_ram.begin");
    if(!xr_memory_init(&memory)){note(log,"error=mem2");goto cleanup;}note(log,"ram=64MiB");
    char keys_path[512];
    if(!join_path(keys_path,sizeof keys_path,root,"keys.bin")){note(log,"error=key_path");goto cleanup;}
    xr_boot_stage("key_file.begin");
    XrKeysStatus keys=xr_kernel_data_load_keys_file(&memory,keys_path);
    note(log,"key_file_status=%u",(unsigned)keys);
    if(keys!=XR_KEYS_OK&&keys!=XR_KEYS_ABSENT)goto cleanup;
    note(log,"telemetry=boot stage=xbe.open path=%s",path);
    file=fopen(path,"rb");if(!file){note(log,"error=xbe_open");goto cleanup;}
    XrXbeDiagnostic d;XrXbeStatus st=xr_xbe_load(file,&memory,&image,&d);fclose(file);file=NULL;
    note(log,"xbe=%s detail=%08x",xr_xbe_status_name(st),d.detail);
    if(st==XR_XBE_IMPORT){
        note(log,"import_count=%u missing_unique=%u",d.import_count,d.missing_count);
        for(unsigned ordinal=0;ordinal<=XR_XBE_MAX_IMPORT_ORDINAL;ordinal++)
            if(xr_xbe_missing_import(&d,ordinal))note(log,"missing_import=%u (0x%03x)",ordinal,ordinal);
    }
    if(st!=XR_XBE_OK)goto cleanup;
    note(log,"entry=%08x thunks=%u tls=%08x",image.entry,image.thunk_count,image.tls);
    xr_boot_stage("dispatch.begin");
    calls=xr_icall_create(p->function_capacity);
    if(!calls||!p->register_functions(&image,calls)||
       (game_hle_hooks&&!xr_icall_install_hle(calls,game_hle_hooks))||
       !xr_icall_seal(calls)){note(log,"error=dispatch_registration");goto cleanup;}
    note(log,"dispatch=sealed");
    heap_snapshot(log,"before_gx2");
    bool handler=WHBAddLogHandler(whb_startup_message);
    gx=hal_gx2_init();
    if(handler)WHBRemoveLogHandler(whb_startup_message);
    heap_snapshot(log,"after_gx2");
    if(!gx){note(log,"error=gx2");goto cleanup;}
    GX2ContextState *tv=WHBGfxGetTVContextState(),*drc=WHBGfxGetDRCContextState();
    note(log,"gx2_context tv=%p tv_list=%p tv_size=%u tv_first=%08x tv_depth=%x drc=%p drc_list=%p drc_size=%u drc_first=%08x drc_depth=%x",
        tv,tv->shadowDisplayList,tv->shadowDisplayListSize,tv->shadowDisplayList[0],WHBGfxGetTVDepthBuffer()->surface.format,
        drc,drc->shadowDisplayList,drc->shadowDisplayListSize,drc->shadowDisplayList[0],WHBGfxGetDRCDepthBuffer()->surface.format);
    /* Allow a console with an incompatible diagnostic to opt out on SD. */
    char skip_path[512];
    FILE *skip=join_path(skip_path,sizeof skip_path,root,"skip-triangle.txt")?fopen(skip_path,"rb"):NULL;
    if(skip){fclose(skip);note(log,"telemetry=gx2_triangle skipped=1");}
    else{
        HalGX2Triangle tri[2]={{0}};
        note(log,"telemetry=gx2_triangle phase=begin");
        bool ok=hal_gx2_boot_triangle(tri);
        note(log,"telemetry=gx2_triangle phase=end retired=%u tv_valid=%u tv_left=%u tv_right=%u drc_valid=%u drc_left=%u drc_right=%u",
             (unsigned)ok,tri[0].valid,tri[0].left,tri[0].right,tri[1].valid,tri[1].left,tri[1].right);
        if(!ok){note(log,"error=gx2_triangle");goto cleanup;}
        xr_sleep_ns(800000000);
    }
    xr_boot_stage("input.begin");
    hal_input_init();input=true;
    xr_boot_stage("audio.begin");
    hal_xr_audio_prepare();ax=xa2_init()!=0;if(!ax){note(log,"error=ax");goto cleanup;}
    xr_boot_stage("shader.begin");
    shader_ok=hal_xr_shader_load(&shader);
    if(!shader_ok){note(log,"error=shader");goto cleanup;}
    xr_boot_stage("nv2a.begin");gpu=xr_nv2a_create(&memory);
    if(!gpu){note(log,"error=nv2a_init");goto cleanup;}
    xr_nv2a_set_guest_pages(gpu,image.pages);
    xr_boot_stage("push_buffer.begin");
    exec=xr_pb_init(&memory,gpu);if(!exec){note(log,"error=nv2a_executor");goto cleanup;}
    HalXrNvConfig cfg={.context=&memory,.read=xr_memory_ram_read,.read_span=texture_span,.width=p->viewport_width,.height=p->viewport_height,.probe_frames=true,.shader=&shader};
    heap_snapshot(log,"before_pools");
    xr_boot_stage("gx2_pools.begin");
    backend=hal_xr_nv2a_register(&cfg);if(!backend){note(log,"error=nv2a_backend");goto cleanup;}
    xr_pvideo_set_sink(gpu,hal_xr_pvideo_submit,NULL);
    xr_memory_bind(&memory,xr_nv2a_bus(gpu),(XrMmioDevice){0});
    xr_boot_stage("apu.begin");
    apu=xr_apu_mmio_create(&memory);if(!apu){note(log,"error=apu_init");goto cleanup;}xr_apu_stream_set_sink(apu,xa2_submit_samples);
    xr_boot_stage("ac97.begin");
    ac97=xr_ac97_create(&memory,xa2_submit_samples);if(!ac97){note(log,"error=ac97_init");goto cleanup;}
    xr_boot_stage("ohci.begin");
    bool paired=false;
    ohci=xr_ohci_create(&memory);if(!ohci||!xr_ohci_attach_gamepad(ohci,hal_input_xid_report,NULL)){note(log,"error=ohci_init");goto cleanup;}
    xr_boot_stage("nvnet.begin");nic=xr_nvnet_create(&memory);if(!nic){note(log,"error=nvnet_init");goto cleanup;}note(log,"gx2=1 input=1 ax=1 nv2a_subset=1 ohci=1 nvnet=1 link=down");
    XrImports imports={&memory,nt,image.pages};GuestJob job={&image,&imports,calls};
    uint64_t cache_partitions=0;xr_guest_load(&memory,xr_kernel_data_address(&memory,40),4,&cache_partitions);
    note(log,"ke_tick_count=%u cache_partitions=%u",xr_kernel_data_update_clock(&memory),(unsigned)cache_partitions);
    audio.apu=apu;audio.ac97=ac97;atomic_init(&audio.ticks,0);
    xr_boot_stage("audio_worker.begin");
    audio_worker=xr_thread_start_affinity(audio_run,&audio,96*1024,15,OS_THREAD_ATTRIB_AFFINITY_CPU0);
    note(log,"apu_worker=%s",audio_worker?"started":"frame_fallback");
    note(log,"nv2a_cpu1=%s",xr_nv2a_worker_start(gpu)?"started":"inline");
    xr_boot_stage("guest_worker.begin");
    worker=xr_thread_start_affinity(guest_run,&job,2*1024*1024,16,OS_THREAD_ATTRIB_AFFINITY_CPU2);
    if(!worker){note(log,"error=thread_create");goto cleanup;}
    note(log,"guest_thread=started");HalDisplayState state=hal_display_init();uint64_t next_beat=xr_monotonic_ns()+UINT64_C(1000000000);
    bool first_tick_after_present=false;
    unsigned startup_polls=0;
    xr_boot_stage("frame_loop.begin");
    for(;;){
        xr_lan_loop();
        xr_lan_frame(presented,"tick");
        xr_kernel_data_update_clock(&memory);
        bool ticked=xr_nv2a_try_tick(gpu);
        if(first_tick_after_present){
            xr_boot_scanout("next_tick",presented,ticked);
            first_tick_after_present=false;
        }
        /* A clear-only pair can precede the first textured push buffer.
         * Track progress even when no third presentation is queued. */
        unsigned poll=presented==2&&startup_polls<64?++startup_polls:0;
        if(poll==1)xr_boot_scanout("next_tick",presented,ticked);
        xr_lan_frame(presented,"input");
        xr_ohci_tick(ohci);
        bool running=WHBProcIsRunning()!=0;
        if(!running||xr_nt_shutdown_pending(nt)){atomic_store_explicit(&stop_requested,true,memory_order_release);}
        uint64_t start=xr_monotonic_ns();
        if(running&&!xr_default_stop_requested()){
            HalMode mode=p->mode?p->mode(p->context):HAL_SINGLE;
            hal_display_mode(&state,mode==HAL_TWO_PLAYER?HAL_TWO_PLAYER:HAL_SINGLE);
            HalInputSnapshot snapshot=hal_input_poll(HAL_KPAD_ANY);
            /* Keep USB addresses stable once enumerated. Only select
             * dual scanout for complementary scene passes in the HAL. */
            static unsigned last_mask=~0u;
            unsigned mask=snapshot.kpad_mask|(snapshot.vpad_valid?16u:0u);
            if(mask!=last_mask){
                xr_telemetry_note("telemetry=xid_sources vpad=%u kpad_mask=%x first_channel=%d ext=%u",
                    snapshot.vpad_valid,snapshot.kpad_mask,snapshot.kpad_channel,
                    snapshot.kpad_valid?snapshot.kpad.extensionType:255);
                last_mask=mask;
            }
            if(!paired && snapshot.kpad_valid &&
               (snapshot.vpad_valid || (snapshot.kpad_mask&(snapshot.kpad_mask-1))))
                paired=xr_ohci_hotplug_second(ohci,hal_input_xid_report,ohci);
            if(paired&&snapshot.kpad_valid&&snapshot.vpad_valid)mode=HAL_TWO_PLAYER;
            HalFramePlan plan=hal_display_plan(&state);
            if(paired&&mode==HAL_TWO_PLAYER)plan.player2=HAL_PAD_KPAD;
            HalTouchEvent touch=hal_input_touch(&state,&snapshot);
            if(p->input)p->input(&snapshot,plan,touch,p->context);
            if(!audio_worker)audio_tick(&audio);
            xr_profile_audio(atomic_exchange_explicit(&audio.ticks,0,memory_order_relaxed));
            xr_lan_frame(presented,"present");
            if(hal_xr_nv2a_present(plan,p->draw_extra,p->overlay,p->context)){
                if(++presented==1){
                    xr_boot_stage("guest_frame.presented");
                    first_tick_after_present=true;
                }else if(presented<=3)xr_boot_scanout("presented",presented,ticked);
            }
            else if(!frames&&!hal_gx2_frame(plan,p->draw_extra,p->overlay,p->context))note(log,"error=gx2_initial_frame");
            if(!hal_gx2_healthy()){
                if(!xr_default_stop_requested())note(log,"error=gx2_context_or_fence frames=%u reason=%u tv_first=%08x drc_first=%08x",hal_gx2_frames(),hal_gx2_fault_code(),tv->shadowDisplayList[0],drc->shadowDisplayList[0]);
                xr_telemetry_checkpoint();
                atomic_store_explicit(&stop_requested,true,memory_order_release);
                xr_nt_request_shutdown(nt);
            }
            if(presented==2&&(poll==4||poll==16||poll==64))
                xr_boot_scanout("waiting_for_geometry",presented,ticked);
            frames++;
        }
        bool done=atomic_load_explicit(&guest_done,memory_order_acquire);
        xr_lan_frame(presented,"apu_clock");
        uint64_t now=xr_monotonic_ns();
        sample_busy(now>=next_beat);
        if(now>=next_beat){XrApuClock clock;bool clock_ok=xr_apu_clock(apu,&clock);
            xr_lan_frame(presented,"apu_log");
            if(clock_ok)xr_telemetry_note("telemetry=apu_clock vp_frames=%llu gp_periods=%llu ep_periods=%llu gp_reset=%08x ep_reset=%08x gp_commands=%llu ssl_packets=%u ssl_starvations=%u ssl_paced_periods=%u ssl_guarded_banks=%u ssl_burst_periods=%u",(unsigned long long)clock.vp_frames,(unsigned long long)clock.gp_periods,(unsigned long long)clock.ep_periods,clock.gp_reset,clock.ep_reset,(unsigned long long)clock.gp_commands,clock.ssl_packets,clock.ssl_starvations,clock.ssl_paced_periods,clock.ssl_guarded_banks,clock.ssl_burst_periods);
            xr_lan_frame(presented,"gx2_stats");
            HalXrNvStats rs=hal_xr_nv2a_stats();extern uint32_t xr_nt_cs_yields(XrNt *);
            xr_lan_frame(presented,"ax_stats");
            HalAudioAxStats audio_stats=hal_audio_ax_stats();
            xr_telemetry_note("telemetry=ax_output callbacks=%u delivered=%llu nonzero=%llu queued=%d underruns=%u",
                  audio_stats.callbacks,(unsigned long long)audio_stats.delivered,
                  (unsigned long long)audio_stats.nonzero,xa2_queued_samples(),xa2_underruns());
            xr_telemetry_note("telemetry=gx2_arena arena_draws=%u attrib_binds=%u attrib_skips=%u arena_flushes=%u",
                              rs.arena_draws,rs.attrib_binds,rs.arena_draws-rs.attrib_binds,rs.arena_flushes);
            xr_lan_frame(presented,"profile");
            XrFrameProfile avg=xr_profile_interval();
#if XR_PROFILE_TOP10
            char hot[512];xr_hot_report(hot,sizeof hot);
#else
            const char *hot="top10=off";
#endif
            xr_lan_frame(presented,"nt_stats");
            xr_telemetry_note("telemetry=gx2_cost frames=%u tv_misc_us=%llu drc_us=%llu scan_us=%llu finish_us=%llu",
                avg.frames,(unsigned long long)avg.tv_misc,(unsigned long long)avg.drc,
                (unsigned long long)avg.scan,(unsigned long long)avg.finish);
            uint32_t yields=xr_nt_cs_yields(nt);
            xr_lan_frame(presented,"stats_log");
            xr_telemetry_note("telemetry=runtime_progress texture_hits=%u texture_uploads=%u texture_refreshes=%u cs_poll_yields=%u texture_snapshot_hits=%u"
                              " matrix_draws=%u matrix_vertices=%u lit_vertices=%u fog_vertices=%u projected_draws=%u profile_frames=%u guest_us=%llu nv2a_us=%llu tex_us=%llu gx2_us=%llu apu_us=%llu tex_decode_us=%llu tex_bind_us=%llu tex_lookup_us=%llu tex_snapshot_us=%llu tex_cube_us=%llu tex_flush_us=%llu tex_upload_us=%llu"
                              " nv2a_pb_parse_us=%llu nv2a_vertex_us=%llu nv2a_state_us=%llu nv2a_gx2_wait_us=%llu vsh_interp_us=%llu vtx_unpack_us=%llu vtx_submit_us=%llu gx2_pack_us=%llu gx2_target_us=%llu gx2_draw_us=%llu gx2_fence_us=%llu gx2_other_us=%llu xmv_ff_decode_us=%llu xmv_yuv_convert_us=%llu xmv_gx2_upload_us=%llu seed_hits=%u seed_misses=%u %s",
                              rs.texture_hits,rs.texture_uploads,rs.texture_refreshes,yields,rs.texture_snapshot_hits,
                              rs.matrix_draws,rs.matrix_vertices,rs.lit_vertices,rs.fog_vertices,rs.projected_draws,avg.frames,(unsigned long long)avg.guest,(unsigned long long)avg.nv2a,
                              (unsigned long long)avg.tex,(unsigned long long)avg.gx2,(unsigned long long)avg.apu,
                              (unsigned long long)avg.decode,(unsigned long long)avg.bind,
                              (unsigned long long)avg.lookup,(unsigned long long)avg.snapshot,(unsigned long long)avg.cube,
                              (unsigned long long)avg.flush,(unsigned long long)avg.upload,
                              (unsigned long long)avg.parse,(unsigned long long)avg.vertex,
                              (unsigned long long)avg.state,(unsigned long long)avg.wait,
                              (unsigned long long)avg.interp,(unsigned long long)avg.unpack,(unsigned long long)avg.submit,
                              (unsigned long long)avg.pack,(unsigned long long)avg.target,(unsigned long long)avg.draw,
                              (unsigned long long)avg.fence,(unsigned long long)avg.other,
                              (unsigned long long)avg.xmv_ff,(unsigned long long)avg.xmv_yuv,
                              (unsigned long long)avg.xmv_upload,rs.seed_hits,rs.seed_misses,hot);
            if(rs.rt_failure[1]){
            const uint32_t *t=rs.rt_failure;
            xr_telemetry_note("telemetry=gx2_rt_failure offset=%08x fmt=%08x pitch=%u clip=%u,%u,%u,%u depth=%u bytes=%u shader=%08x",t[0],t[1],t[2],t[3],t[4],t[5],t[6],t[7],t[8],t[9]);
        }
        if(rs.alias_reason){xr_telemetry_note("telemetry=gx2_alias_failure reason=%u surface=%08x size=%ux%u pitch=%u format=%08x detail=%08x",rs.alias_reason,rs.alias_addr,rs.alias_width,rs.alias_height,rs.alias_pitch,rs.alias_format,rs.alias_byte);}if(rs.texture_fail_reason)xr_telemetry_note("telemetry=gx2_texture_failure reason=%u format=%02x width=%u height=%u offset=%08x frame_bytes=%u",rs.texture_fail_reason,rs.texture_fail_format,rs.texture_fail_width,rs.texture_fail_height,rs.texture_fail_offset,rs.texture_fail_frame_bytes);xr_telemetry_note("telemetry=gx2_frames accepted=%u rejected=%u queued=%u dropped=%u render_errors=%u draws_presented=%u first_reject=%u last_reject=%u detail=%08x queue_depth=%u queue_peak=%u queue_overflow=%u pvideo_frames=%u yuv_draws_presented=%u offscreen_passes=%u offscreen_samples=%u four_submitted=%u four_presented=%u clip_diffuse=%u scene_resolves=%u rt_reused=%u rt_preserved=%u rt_reseeds=%u rt_feedback=%u cube_groups=%u cube_rebinds=%u cube_deferred=%u cube_hits=%u",rs.accepted,rs.rejected,rs.frames,rs.dropped,rs.render_errors,rs.draws_presented,rs.first_reject,rs.last_reject,rs.reject_detail,rs.queue_depth,rs.queue_peak,rs.queue_overflow,hal_xr_pvideo_frames(),rs.yuv_draws_presented,rs.offscreen_passes,rs.offscreen_samples,rs.four_submitted,rs.four_presented,rs.clip_diffuse,rs.scene_resolves,rs.rt_reused,rs.rt_preserved,rs.rt_reseeds,rs.rt_feedback,rs.cube_groups,rs.cube_rebinds,rs.cube_deferred,rs.cube_hits);if(rs.linear_samples)xr_telemetry_note("telemetry=kelvin_linear format=%02x samples=%u nonblack=%u zero_alpha=%u opaque=%u",rs.linear_format,rs.linear_samples,rs.linear_nonblack,rs.linear_zero_alpha,rs.linear_opaque);if(rs.first_reject==3||rs.last_reject==3)xr_telemetry_note("telemetry=gx2_combiner final0=%08x final1=%08x cicw=%08x aicw=%08x cocw=%08x aocw=%08x cicw1=%08x aicw1=%08x cocw1=%08x aocw1=%08x shader=%08x keep=%08x blend=%u atest=%u ctl=%08x",rs.rc_words[0],rs.rc_words[1],rs.rc_words[2],rs.rc_words[3],rs.rc_words[4],rs.rc_words[5],rs.rc_words[6],rs.rc_words[7],rs.rc_words[8],rs.rc_words[9],rs.rc_words[10],rs.rc_words[11],rs.rc_words[12],rs.rc_words[13],rs.rc_words[14]);if(rs.probe_attempts)xr_telemetry_note("telemetry=gx2_framebuffer attempts=%u readable=%u width=%u height=%u samples=%u changed=%u nonblack=%u nonuniform=%u hash=%08x",rs.probe_attempts,rs.probe_ok,rs.probe.width,rs.probe.height,rs.probe.samples,rs.probe.changed,rs.probe.nonblack,rs.probe.nonuniform,rs.probe.hash);
            xr_lan_frame(presented,"pcm_count");
            xr_telemetry_heartbeat(xa2_samples_played(),frames,presented,done,false);next_beat=now+UINT64_C(1000000000);}
        xr_lan_frame(presented,"pace");
        if(done)break;
        uint64_t elapsed=xr_monotonic_ns()-start;
        if(elapsed<16666667u)xr_sleep_ns(16666667u-elapsed);
    }
    if(!xr_thread_join(&worker,&guest_status)){note(log,"error=thread_join");goto cleanup;}
    xr_nv2a_worker_stop(gpu);
    /* Guest may publish a final frame just after the preceding poll. */
    if(!xr_default_stop_requested()&&hal_xr_nv2a_present(hal_display_plan(&state),p->draw_extra,p->overlay,p->context))presented++;
    xr_telemetry_heartbeat(xa2_samples_played(),frames,presented,true,true);
    HalXrNvStats stats=hal_xr_nv2a_stats();
    note(log,"guest_return=%d frames=%u presented=%u accepted=%u rejected=%u render_errors=%u",
         guest_status,frames,presented,stats.accepted,stats.rejected,stats.render_errors);
    note(log,"gx2_frames=%u gx2_owner_rejections=%u",hal_gx2_frames(),hal_gx2_rejected_calls());
    result=guest_status||stats.rejected||stats.render_errors||xr_pb_faulted()||!hal_gx2_healthy()||hal_gx2_rejected_calls()?1:0;
cleanup:
    if(log&&xr_telemetry_active())xr_boot_stage("cleanup.begin");
    atomic_store_explicit(&stop_requested,true,memory_order_release);
    if(worker&&!xr_thread_join(&worker,&guest_status)){
        /* No safe way to reclaim live guest objects. Stop rather than UAF. */
        note(log,"fatal=guest_join_failed");abort();
    }
    if(audio_worker&&!xr_thread_join(&audio_worker,NULL)){
        note(log,"fatal=audio_join_failed");abort();
    }
    if(gpu)xr_nv2a_worker_stop(gpu);
    if(file)fclose(file);
    if(memory.ram)xr_memory_bind(&memory,(XrMmioDevice){0},(XrMmioDevice){0});
    if(nic)xr_nvnet_destroy(nic);
    if(ohci)xr_ohci_destroy(ohci);
    if(apu)xr_apu_mmio_destroy(apu);
    if(ac97)xr_ac97_destroy(ac97);
    if(backend)hal_xr_nv2a_unregister();
    if(exec)xr_pb_shutdown();
    if(gpu)xr_nv2a_destroy(gpu);
    if(shader_ok)hal_xr_shader_free(&shader);
    if(ax)xa2_shutdown();
    if(input)hal_input_shutdown();
    if(gx)hal_gx2_shutdown();
    xr_icall_destroy(calls);xr_nt_destroy(nt);xr_xbe_unload(&image);xr_memory_shutdown(&memory);
    note(log,"exit=%d",result);if(log){xr_telemetry_end();fclose(log);}
    if(mounted)WHBUnmountSdCard();
    WHBProcShutdown();return result;
}
