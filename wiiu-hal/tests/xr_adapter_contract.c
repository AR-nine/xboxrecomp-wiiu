/* Test fixture only: synthetic executor and metadata ABI, never linked into external title. */
#include "hal/xboxrecomp_adapter.h"
#include "nv2a_pb_state.h"
#include "nv2a_combiner.h"
#include "apu_xaudio2.h"
#include "xbox_soundtrack.h"
#include <whb/proc.h>
#include <whb/sdcard.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
static struct nv2a_pb_gpu g;
static struct nv2a_pb_vsh v;
static const struct nv2a_pb_backend *hooks;
const struct nv2a_pb_gpu *nv2a_pb_gpu_state(void){return &g;}
const struct nv2a_pb_vsh *nv2a_pb_vsh_state(void){return &v;}
const struct nv2a_pb_backend *nv2a_pb_get_backend(void){return hooks;}
void nv2a_pb_set_backend(const struct nv2a_pb_backend *b){hooks=b;}
void xbox_SoundtrackInfo(char *dir,size_t cap,int *st,int *songs){if(dir&&cap)dir[0]=0;if(st)*st=0;if(songs)*songs=0;}
int xbox_SoundtrackActive(void){return 0;}
static uint8_t guest[256];
static bool read_guest(void *unused,uint32_t p,void *dst,size_t n){(void)unused;if(p>sizeof guest||n>sizeof guest-p)return false;memcpy(dst,guest+p,n);return true;}
static void putf(unsigned off,float f){uint32_t u;memcpy(&u,&f,4);for(unsigned j=0;j<4;j++)guest[off+j]=(uint8_t)(u>>(8*j));}
static int called;
static void next(void *ctx){(void)ctx;called++;}
int main(void){
    WHBProcInit();bool gx=hal_gx2_init();WHBGfxShaderGroup shader={0};bool loaded=gx&&hal_xr_shader_load(&shader);
    unsigned checks=0,fail=0;
#define CHECK(x) do{checks++;if(!(x))fail++;}while(0)
    CHECK(loaded);
    if(loaded){
        HalXrNvConfig cfg={.read=read_guest,.width=640,.height=480,.shader=&shader};
        CHECK(hal_xr_nv2a_register(&cfg));CHECK(hooks&&hooks->on_draw&&hooks->on_clear&&hooks->on_flip);
        g.clip_w=640;g.clip_h=480;g.color_offset=16;g.format=0x20;
        VertexAttr attrs[16]={0};attrs[0]=(VertexAttr){0,2,4,16};
        float xyz[3][4]={{100,100,0,1},{500,100,0,1},{100,400,0,1}};
        for(unsigned i=0;i<3;i++)for(unsigned j=0;j<4;j++)putf(i*16+j*4,xyz[i][j]);
        uint16_t idx[]={0,1,2};struct nv2a_pb_draw d={.prim=NV_PRIM_TRIANGLES,.attr=attrs,.idx=idx,.idx_count=3};
        /* Direct final combiner V0*1 and V0 alpha. Compare to actual evaluator. */
        v.rc_set=1;v.rc_fcw0=0x04200000;v.rc_fcw1=0x00001400;
        Nv2aCombiner rc={.final0=v.rc_fcw0,.final1=v.rc_fcw1};float col[4]={.2f,.4f,.6f,.8f},zero[4]={0},tex[4][4]={{0}},out[4];
        nv2a_rc_eval(&rc,col,zero,zero,tex,out);CHECK(fabsf(out[0]-.2f)<.001f&&fabsf(out[3]-.8f)<.001f);
        hooks->on_clear(0xf0);hooks->on_draw(&d);hooks->on_flip(16,2560);
        HalXrNvStats s=hal_xr_nv2a_stats();CHECK(s.accepted==1&&s.frames==1&&s.rejected==0);
        HalDisplayState state=hal_display_init();CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        /* One general stage multiplies V0 by T0, including alpha. */
        attrs[9]=(VertexAttr){64,2,2,8};guest[128]=64;guest[129]=128;guest[130]=255;guest[131]=128;
        g.tex=(Texture){.offset=128,.width=1,.height=1,.pitch=4,.color=0x12,.valid=1};
        v.rc_ctl=1;v.rc_cicw[0]=0x04080000;v.rc_aicw[0]=0x14180000;v.rc_cocw[0]=v.rc_aocw[0]=0xc0;
        v.rc_fcw0=0x0c200000;v.rc_fcw1=0x00001c00;
        rc=(Nv2aCombiner){.control=1,.final0=v.rc_fcw0,.final1=v.rc_fcw1};
        rc.color_icw[0]=v.rc_cicw[0];rc.alpha_icw[0]=v.rc_aicw[0];rc.color_ocw[0]=rc.alpha_ocw[0]=0xc0;
        tex[0][0]=.5f;tex[0][1]=.25f;tex[0][2]=1;tex[0][3]=.5f;
        nv2a_rc_eval(&rc,col,zero,zero,tex,out);CHECK(fabsf(out[0]-.1f)<.001f&&fabsf(out[3]-.4f)<.001f);
        hooks->on_draw(&d);hooks->on_flip(16,2560);s=hal_xr_nv2a_stats();CHECK(s.accepted==2&&s.frames==2&&s.rejected==0);
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        d.program=1;hooks->on_draw(&d);hooks->on_flip(16,2560);s=hal_xr_nv2a_stats();CHECK(s.rejected==1&&s.dropped==1);
        hal_xr_nv2a_unregister();CHECK(!hooks);hal_xr_shader_free(&shader);
    }
    hal_xr_audio_prepare();CHECK(xa2_channels()==2);CHECK(xa2_init());
    if(xa2_is_active()){int16_t silence[128*2]={0};CHECK(xa2_submit_samples(silence,128));xa2_expect_drain();hal_xr_audio_pump();xa2_shutdown();}
    CHECK(!xa2_is_active());HalMediaCallbacks cb={.next=next};hal_xr_audio_set_transport(&cb);HalMediaCallbacks media=hal_xr_audio_media_callbacks();
    HalDisplayState state=hal_display_init();HalTouchEvent t={.active=true,.pressed=true,.x=260,.y=430};hal_media_touch(hal_display_plan(&state),t,&media);CHECK(called==1);hal_display_mode(&state,HAL_TWO_PLAYER);hal_media_touch(hal_display_plan(&state),t,&media);CHECK(called==1);
    if(WHBMountSdCard()){char path[256];snprintf(path,sizeof path,"%s/xr_adapter_contract.txt",WHBGetSdCardMountPath());FILE *f=fopen(path,"w");if(f){fprintf(f,"checks=%u\nfail=%u\nshader_loaded=%d\n",checks,fail,loaded);fclose(f);}WHBUnmountSdCard();}
    while(gx&&WHBProcIsRunning()){WHBGfxBeginRender();WHBGfxBeginRenderTV();WHBGfxClearColor(fail?.6f:0,fail?0:.5f,0,1);WHBGfxFinishRenderTV();WHBGfxBeginRenderDRC();WHBGfxClearColor(fail?.6f:0,fail?0:.5f,0,1);WHBGfxFinishRenderDRC();WHBGfxFinishRender();}
    if(gx)hal_gx2_shutdown();WHBProcShutdown();return fail?1:0;
}
