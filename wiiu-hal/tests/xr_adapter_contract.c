/* Test fixture only: synthetic executor and metadata ABI, never linked into external title. */
#include "hal/xboxrecomp_adapter.h"
#include "nv2a_pb_state.h"
#include "hal/kelvin_texel.h"
#include "hal/kelvin_clip.h"
#include "hal/xr_pool_limits.h"
#include "hal/gx2_clip_exports.h"
#include "hal/gx2_wiiu.h"
#include "xr_mem2_pressure.h"
#include "../src/nv2a_arena.h"
#include "../src/rear_view.h"
#include "nv2a_combiner.h"
#include "nv2a_wiiu_combiner_variant.h"
#include "apu_xaudio2.h"
#include "hal/audio_ax.h"
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include "xbox_soundtrack.h"
#include <whb/proc.h>
#include <whb/sdcard.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
static bool native_hd;
bool hal_xr_widescreen(void){return native_hd;}
static bool mirror_test;
static unsigned mirrors;
static bool rear_test;
static unsigned rear_presented, split_views;
static unsigned rear_holds;
static bool repeat_test;
bool hal_xr_rear_repeat(void){return repeat_test;}
uint32_t hal_xr_rear_heading(void){return rear_test?0x8001u:0;}
void hal_xr_rear_position(float *p){p[0]=p[1]=p[2]=0;}
extern void hal_xr_material_draw(const struct nv2a_pb_draw *,const float [4][4],
                                 const float *,const float *,bool,bool);
bool hal_xr_aux_mirror(void){return mirror_test;}
static bool scene_words(const GX2VertexShader *vs){
    float m[16];hal_mvp_identity(m);
    m[12]=-2.5f;
    uint8_t bytes[64];
    hal_gx2_pack_mvp(vs,bytes,m);
    static const uint8_t one[]={0,0,0x80,0x3f},shift[]={0,0,0x20,0xc0};
    return !memcmp(bytes,one,4)&&!memcmp(bytes+60,one,4)&&
           !memcmp(bytes+48,shift,4)&&!memcmp(bytes+12,"\0\0\0\0",4);
}
/* Provide a distinct prepared base. Return a short level and then misses
 * to verify that even a partially cached chain uses the regular decoder. */
static unsigned prepared_requests;
static uint8_t prepared_base[16*8*4];
static const uint8_t *lookup_base(const HalTexImage *m,size_t *n){
    prepared_requests++;
    if(m->width==16){*n=sizeof prepared_base;return prepared_base;}
    if(m->width==8){*n=1;return prepared_base;}
    return NULL;
}
static unsigned init_events,swap_events,boot_allocations,texture_allocations,preparations,state_fences;
void xr_boot_event(const char *tag,const void *p,size_t bytes){
    if(bytes){
        if(p)boot_allocations++;
        if(p&&!strcmp(tag,"texture"))texture_allocations++;
        return;
    }
    if(!strcmp(tag,"GX2Init.begin")||!strcmp(tag,"GX2Init.returned"))init_events++;
    if(!strncmp(tag,"GX2SwapScanBuffers.",19))swap_events++;
}
static char probes[10][144];
static unsigned probe_count,draw_starts,draw_completions,present_results,quad_probes,quad_controls,quad_variants,quad_coverage,quad_position,native_probes;
void xr_telemetry_note(const char *fmt,...){
    if(!strncmp(fmt,"telemetry=gx2_split ",20))split_views++;
    if(!strncmp(fmt,"telemetry=gx2_rear_hold ",24))rear_holds++;
    if(!strncmp(fmt,"telemetry=gx2_rear ",19)){
        char record[240];
        va_list ap;va_start(ap,fmt);
        vsnprintf(record,sizeof record,fmt,ap);va_end(ap);
        if(strstr(record,"target=854x480 draws=2 ")&&strstr(record,"errors=0")&&strstr(record,"sky=1 horizon=1"))
            rear_presented++;
    }
    if(!strcmp(fmt,"telemetry=gx2_aux source=tv"))mirrors++;
    if(!strcmp(fmt,"telemetry=gx2_state_retired frame=%u"))state_fences++;
    if(!strncmp(fmt,"telemetry=gx2_native_probe ",27))native_probes++;
    if(!strncmp(fmt,"telemetry=gx2_quad_position ",28))quad_position++;
    if(!strncmp(fmt,"telemetry=gx2_quad_coverage ",28))quad_coverage++;
    if(!strncmp(fmt,"telemetry=gx2_quad_variant ",27))quad_variants++;
    if(!strncmp(fmt,"telemetry=gx2_quad_control ",27))quad_controls++;
    if(!strncmp(fmt,"telemetry=gx2_quad_probe ",25))quad_probes++;
    if(!strncmp(fmt,"telemetry=gx2_prepare ",22))preparations++;
    if(!strncmp(fmt,"telemetry=gx2_present_result ",29))present_results++;
    if(!strncmp(fmt,"telemetry=gx2_first_draw ",25))draw_starts++;
    if(!strncmp(fmt,"telemetry=gx2_draw_retired ",27))draw_completions++;
    if(probe_count>=10||strncmp(fmt,"telemetry=texture_rgb ",22))return;
    va_list args;va_start(args,fmt);
    vsnprintf(probes[probe_count++],144,fmt,args);
    va_end(args);
}
#include <string.h>
#include <math.h>
#include <coreinit/core.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
static struct nv2a_pb_gpu g;
static uint32_t tex_regs[NV_TEX_REGS];
const uint32_t *nv2a_pb_tex_regs(void){return tex_regs;}
static struct nv2a_pb_vsh v;
float nv2a_pb_point_size(void){return 4.f;}
int nv2a_pb_dither_enabled(void){return 1;}
static const struct nv2a_pb_backend *hooks;
const struct nv2a_pb_gpu *nv2a_pb_gpu_state(void){return &g;}
const struct nv2a_pb_vsh *nv2a_pb_vsh_state(void){return &v;}
const struct nv2a_pb_backend *nv2a_pb_get_backend(void){return hooks;}
void nv2a_pb_set_backend(const struct nv2a_pb_backend *b){hooks=b;}
void xbox_SoundtrackInfo(char *dir,size_t cap,int *st,int *songs){if(dir&&cap)dir[0]=0;if(st)*st=0;if(songs)*songs=0;}
int xbox_SoundtrackActive(void){return 0;}
static uint8_t guest[4*1024*1024];
static uint64_t test_epoch;
enum {BC_BASE=0x80000};
static unsigned bc_reads,p8_reads,p8_spans;
static bool map_bc;
static const uint8_t *guest_span(void *unused,uint32_t p,size_t n){
    (void)unused;
    /* Leave BC on the bounded-copy fallback for its read-count contract. */
    if(p==0x90000)p8_spans++;
    if((p==BC_BASE&&!map_bc)||p>sizeof guest||n>sizeof guest-p)return NULL;
    return guest+p;
}
uint64_t nv2a_pb_ram_epoch(void){return test_epoch;}
/* Only the BC3 fixture models a known write history. All other clients
 * exercise the unknown-history fallback. */
static unsigned bc_window,bc_queries;
bool nv2a_pb_ram_dirty(uint64_t since,uint32_t base,uint32_t size,uint32_t *off,uint32_t *n){
    if(!bc_window||base!=BC_BASE||size!=320||since+1!=test_epoch)return false;
    *off=267;*n=bc_window==2;
    bc_queries++;
    return true;
}
static bool read_guest(void *unused,uint32_t p,void *dst,size_t n){(void)unused;if(p>sizeof guest||n>sizeof guest-p)return false;if(p==BC_BASE)bc_reads++;if(p==0x90000)p8_reads++;memcpy(dst,guest+p,n);return true;}
static void putf(unsigned off,float f){uint32_t u;memcpy(&u,&f,4);for(unsigned j=0;j<4;j++)guest[off+j]=(uint8_t)(u>>(8*j));}
static int called;
static void next(void *ctx){(void)ctx;called++;}
static OSThread other;
static unsigned char other_stack[65536] __attribute__((aligned(32)));
static int nonowner(int argc,void *arg){
    (void)argc;(void)arg;
    HalFramePlan plan=hal_display_plan(&(HalDisplayState){0});
    return OSGetCoreId()==2&&!hal_gx2_frame(plan,NULL,NULL,NULL)&&
           !hal_xr_nv2a_present(plan,NULL,NULL,NULL)?0:1;
}
static bool program_ok(const void *p,uint32_t bytes,const GX2RBuffer *b){
    const uint8_t *code=p;
    uint32_t capacity=hal_gx2_program_capacity(bytes);
    if(!capacity||!p||((uintptr_t)p&(GX2_SHADER_PROGRAM_ALIGNMENT-1)))return false;
    if(b&&(b->buffer!=p||b->elemCount!=1||b->elemSize!=capacity))return false;
    for(uint32_t i=bytes;i<capacity;i++)if(code[i])return false;
    return true;
}
static bool group_ok(const WHBGfxShaderGroup *group){
    const GX2VertexShader *vs=group->vertexShader;
    const GX2PixelShader *ps=group->pixelShader;
    const GX2FetchShader *fs=&group->fetchShader;
    for(unsigned i=0;i<group->numAttributes;i++)
        if(group->attributes[i].endianSwap!=GX2_ENDIAN_SWAP_8_IN_32)return false;
    return vs&&ps&&program_ok(vs->program,vs->size,&vs->gx2rBuffer)&&
        program_ok(ps->program,ps->size,&ps->gx2rBuffer)&&fs->program==group->fetchShaderProgram&&
        fs->size==GX2CalcFetchShaderSizeEx(group->numAttributes,GX2_FETCH_SHADER_TESSELLATION_NONE,
                                          GX2_TESSELLATION_MODE_DISCRETE)&&
        program_ok(fs->program,fs->size,NULL);
}
#include "hal/wii_remote.h"
#include "hal/input_wiiu.h"
int main(void){
    WHBProcInit();bool gx=hal_gx2_init();WHBGfxShaderGroup shader={0};bool loaded=gx&&hal_xr_shader_load(&shader);
    unsigned checks=0,fail=0,stress_frames=0; char failures[1024]={0}; size_t flen=0; uint64_t stress_ms=0;
#define CHECK(x) do{checks++;if(!(x)){fail++;if(flen<sizeof failures-1)flen+=snprintf(failures+flen,sizeof failures-flen,"%u:%s\n",__LINE__,#x);}}while(0)
    {
        KPADStatus k={0};const uint32_t *map=NULL;uint32_t held=0;float axes[4]={0},lt=0,rt=0;
        k.extensionType=WPAD_EXT_CLASSIC;
        k.classic.hold=WPAD_CLASSIC_BUTTON_ZR|WPAD_CLASSIC_BUTTON_L|WPAD_CLASSIC_BUTTON_A;
        k.classic.leftStick.x=-.5f;k.classic.rightStick.y=.75f;
        CHECK(hal_wii_controls(&k,&map,&held,axes,&lt,&rt));
        CHECK(lt==1&&rt==1&&axes[0]==-.5f&&axes[3]==.75f&&(held&map[8]));
        k.classic.hold=WPAD_CLASSIC_BUTTON_ZL|WPAD_CLASSIC_BUTTON_R;
        CHECK(hal_wii_controls(&k,&map,&held,axes,&lt,&rt)&&lt==1&&rt==1);
        k.classic.hold=0;k.classic.leftTrigger=.25f;k.classic.rightTrigger=.5f;
        CHECK(hal_wii_controls(&k,&map,&held,axes,&lt,&rt)&&lt==.25f&&rt==.5f);
        k=(KPADStatus){.extensionType=WPAD_EXT_NUNCHUK,.hold=WPAD_BUTTON_A|WPAD_BUTTON_PLUS};
        k.nunchuk.stick.x=-.625f;k.nunchuk.hold=WPAD_BUTTON_C|WPAD_BUTTON_Z;
        CHECK(hal_wii_controls(&k,&map,&held,axes,&lt,&rt)&&axes[0]==-.625f);
        CHECK(rt==1&&lt==1&&(held&map[4])&&(held&map[10])&&!(held&map[8]));
        k.hold=WPAD_BUTTON_B;k.nunchuk.hold=0;
        CHECK(hal_wii_controls(&k,&map,&held,axes,&lt,&rt)&&!lt&&!rt&&(held&map[8]));
        k=(KPADStatus){.extensionType=WPAD_EXT_CORE,.hold=WPAD_BUTTON_A|WPAD_BUTTON_2|WPAD_BUTTON_UP};
        k.acc.y=.07f;
        CHECK(hal_wii_controls(&k,&map,&held,axes,&lt,&rt)&&!axes[0]&&rt&&!lt&&(held&map[10])&&(held&map[2]));
        k.hold=WPAD_BUTTON_1|WPAD_BUTTON_B;k.acc.y=-.8f;
        CHECK(hal_wii_controls(&k,&map,&held,axes,&lt,&rt)&&axes[0]==-1&&lt&&!rt&&(held&map[8]));
        CHECK(hal_remote_steer(.4f)>.49f&&hal_remote_steer(.4f)<.51f);
        CHECK(hal_remote_steer(-.4f)==-hal_remote_steer(.4f)&&hal_remote_steer(1.f)==1.f);
        k.extensionType=0xff;
        CHECK(hal_input_mirror(false,true,true));
        CHECK(!hal_input_mirror(true,true,true));
        CHECK(!hal_input_mirror(false,false,true));
        CHECK(!hal_input_mirror(false,true,false));
        CHECK(!hal_wii_controls(&k,&map,&held,axes,&lt,&rt));
    }
    HalGX2Triangle triangle[2]={{0}};
    CHECK(gx&&hal_gx2_boot_triangle(triangle));
    CHECK(hal_gx2_frames()==0&&hal_gx2_healthy());
    for(unsigned i=0;i<2;i++){
        CHECK(!triangle[i].valid||(triangle[i].left&&triangle[i].right));
        CHECK(!triangle[i].valid||triangle[i].left==triangle[i].right);
    }
    CHECK(loaded);
    CHECK(loaded&&group_ok(&shader));
    WHBGfxShaderGroup movie={0};
    bool planar=hal_xr_yuv_shader_load(&movie);
    CHECK(planar&&group_ok(&movie)&&movie.pixelShader->samplerVarCount==3);
    if(planar)hal_xr_shader_free(&movie);
    const GX2VertexShader *direct=loaded?hal_xr_identity_variant(shader.vertexShader):NULL;
    CHECK(direct&&direct->program!=shader.vertexShader->program&&direct->size==192&&
          direct->mode==shader.vertexShader->mode);
    WHBGfxShaderGroup reference={0};
    bool ref_ok=gx&&hal_xr_whb_scene(&reference);
    CHECK(ref_ok);
    if(ref_ok){
        CHECK(reference.vertexShader->size==192&&reference.pixelShader->size==80&&reference.fetchShader.size==64);
        WHBGfxFreeShaderGroup(&reference);
    }
    if(direct){
        const GX2VertexShader *point=hal_xr_center_variant(shader.vertexShader);
        CHECK(point&&point->program!=direct->program&&point->size==192);
        if(point){
            const uint8_t *v=point->program,*orig=shader.vertexShader->program;
            CHECK(!memcmp(v,orig,20)&&v[20]==0x24&&v[21]==0x0b&&!memcmp(v+22,orig+22,170));
        }
        const uint8_t *base=shader.vertexShader->program,*alt=direct->program;
        CHECK(base[17]==0x20&&alt[17]==0xa0&&!memcmp(base,alt,17)&&!memcmp(base+18,alt+18,174));
        GX2VertexShader invalid=*shader.vertexShader;invalid.size=32;
        CHECK(!hal_xr_identity_variant(&invalid));
    }
    CHECK(loaded&&shader.vertexShader->size==192&&shader.pixelShader->size==80&&
          shader.vertexShader->uniformBlockCount==1&&shader.numAttributes==3);
    CHECK(loaded&&shader.vertexShader->mode==GX2_SHADER_MODE_UNIFORM_BLOCK&&
          !hal_gx2_clip_shader(shader.vertexShader));
    CHECK(!hal_gx2_program_capacity(0)&&!hal_gx2_program_capacity(UINT32_MAX));
    CHECK(hal_gx2_program_capacity(32)==256&&hal_gx2_program_capacity(64)==256);
    CHECK(hal_gx2_program_capacity(256)==256&&hal_gx2_program_capacity(400)==512);
    {
        uint8_t ps[400]={0x30,0,0,0,0,0,0xc0,0x80,0x20,0,0,0,0,0,0x0c,0xa0,
                         0,0,0,0,0x88,6,0x20,0x94};
        CHECK(!hal_gx2_normalize_clip_pixel(ps,399));
        ps[16]=1;
        CHECK(!hal_gx2_normalize_clip_pixel(ps,sizeof ps)&&!ps[19]);
        ps[16]=0;
        CHECK(hal_gx2_normalize_clip_pixel(ps,sizeof ps)&&ps[19]==0xc0&&ps[20]==0x88);
        CHECK(!hal_gx2_normalize_clip_pixel(ps,sizeof ps));
        static uint8_t data[512] __attribute__((aligned(256)));
        GX2Surface surface={.image=data,.imageSize=256,.alignment=256,.mipLevels=2,
                            .mipmaps=data+256,.mipmapSize=256};
        CHECK(hal_gx2_surface_aligned(&surface));
        surface.mipmaps=data+255;
        CHECK(!hal_gx2_surface_aligned(&surface));
        surface.mipLevels=1;surface.image=data+1;
        CHECK(!hal_gx2_surface_aligned(&surface));
    }
    {
        /* The embedded GFD stores little-endian Latte CF words on PPC. */
        const uint32_t src[]={0,0x09800000,0xa03c,0x94000688,0x14000,0x14000908,0x1c001,0x14200688};
        const uint32_t dst[]={0,0x89800000,0xc000a03c,0x94000688,0xc0014000,0x93800908,0xc001c001,0x94200688};
        uint8_t code[32],expected[32],other[32];
        for(unsigned i=0;i<32;i++){
            code[i]=(uint8_t)(src[i/4]>>(8*(i%4)));
            expected[i]=(uint8_t)(dst[i/4]>>(8*(i%4)));
        }
        CHECK(!hal_gx2_normalize_clip_exports(code,31));
        code[24]=2;memcpy(other,code,sizeof code);
        CHECK(!hal_gx2_normalize_clip_exports(code,32)&&!memcmp(code,other,32));
        code[24]=1;
        CHECK(hal_gx2_normalize_clip_exports(code,32)&&!memcmp(code,expected,32));
        CHECK(!hal_gx2_normalize_clip_exports(code,32)&&!memcmp(code,expected,32));
    }
    CHECK(init_events==2&&boot_allocations>=4);
    const unsigned mib=1024u*1024u;
    HalXrPoolLimits high=hal_xr_pool_limits(512*mib),mid=hal_xr_pool_limits(256*mib),low=hal_xr_pool_limits(192*mib);
    CHECK(hal_texture_budget(0)==0);
    CHECK(hal_texture_fits(255*mib,mib,256*mib)&&!hal_texture_fits(255*mib,mib+1,256*mib));
    CHECK(!hal_texture_fits(UINT32_MAX,1,HAL_TEXTURE_CACHE_MAX));
    {
        static uint8_t rows[2][4100];
        CHECK(hal_texture_rows_equal(rows[0],rows[1],4099,64));
        rows[1][4098]=1;
        CHECK(!hal_texture_rows_equal(rows[0],rows[1],4099,64));
        CHECK(hal_texture_rows_equal(rows[0],rows[1],4098,64));
        rows[1][0]=1;
        CHECK(!hal_texture_rows_equal(rows[0],rows[1],4096,64));
        HalSourceAge age={0};unsigned fast=0;
        memset(rows,0,sizeof rows);
        CHECK(hal_static_equal(&age,1,0,1,rows[0],rows[1],4099,&fast));
        CHECK(hal_static_equal(&age,2,0,1,rows[0],rows[1],4099,&fast)&&!fast);
        CHECK(hal_static_equal(&age,3,0,1,rows[0],rows[1],4099,&fast)&&fast==1);
        rows[1][4098]=1;
        CHECK(!hal_static_equal(&age,4,0,1,rows[0],rows[1],4099,&fast));
        rows[1][4098]=0;age=(HalSourceAge){15,2};rows[1][1111]=1;
        CHECK(!hal_static_equal(&age,16,0,1,rows[0],rows[1],4099,&fast));
        age=(HalSourceAge){16,2};
        CHECK(!hal_static_equal(&age,17,0,0,rows[0],rows[1],4099,&fast));
        age=(HalSourceAge){16,2};
        CHECK(!hal_static_equal(&age,19,0,1,rows[0],rows[1],4099,&fast));
        /* A prepared small source keeps the same RT and audit policy. */
        age=(HalSourceAge){0}; fast=0;
        CHECK(hal_static_equal_min(128,&age,1,0,1,rows[0],rows[1],256,&fast));
        CHECK(hal_static_equal_min(128,&age,2,0,1,rows[0],rows[1],256,&fast));
        CHECK(hal_static_equal_min(128,&age,3,0,1,rows[0],rows[1],256,&fast)&&fast==1);
        rows[1][53]=1;
        CHECK(!hal_static_equal_min(128,&age,4,0,0,rows[0],rows[1],256,&fast));
        age=(HalSourceAge){15,2};
        CHECK(!hal_static_equal_min(128,&age,16,0,1,rows[0],rows[1],256,&fast));
        rows[1][53]=0;
        uint32_t x[19]={0},y[19]={0};
        CHECK(hal_texture_equal(x,y,sizeof x));
        y[11]=1;
        CHECK(!hal_texture_equal(x,y,sizeof x));
        y[11]=0;((uint8_t *)y)[74]=3;
        CHECK(hal_texture_equal(x,y,74)&&!hal_texture_equal(x,y,75));
    }
    CHECK(hal_texture_budget(512*mib)==256*mib);
    CHECK(hal_texture_budget(128*mib+1)==64*mib);
    CHECK(hal_texture_budget(768*mib)==384*mib);
    CHECK(hal_texture_budget(UINT32_MAX)==384*mib);
    CHECK(!hal_texture_fits(0,1,0));
    CHECK(high.texture_bytes==48*mib&&high.arena_bytes==48*mib&&high.cube_slots==12);
    CHECK(mid.texture_bytes==24*mib&&mid.arena_bytes==24*mib&&mid.seed_bytes==4*mib);
    CHECK(low.texture_bytes==12*mib&&low.arena_bytes==12*mib&&low.seed_bytes==2*mib);
    CHECK(low.cube_slots>=6&&low.display_slots>=3);
    CHECK(hal_xr_retry_capacity(16*mib,5*mib)==8*mib);
    CHECK(hal_xr_retry_capacity(8*mib,5*mib)==5*mib);
    CHECK(!hal_xr_retry_capacity(5*mib,5*mib));
    HalGX2HeapInfo measured=hal_gx2_heap_info(true);
    unsigned budget=hal_gx2_heap_budget();
    if(measured.free_bytes==UINT32_MAX){
        CHECK(!budget&&hal_xr_pool_limits(budget).arena_bytes==low.arena_bytes);
    }else{
        CHECK(measured.largest<=measured.free_bytes&&budget<=measured.free_bytes);
    }
    XrMem2Pressure pressure={0};
    unsigned held_mib=xr_mem2_press(&pressure);
    unsigned constrained=hal_gx2_heap_budget();
    CHECK(held_mib>0&&held_mib<=XR_PRESSURE_BLOCKS*XR_PRESSURE_BLOCK_MIB);
    CHECK(!constrained||!budget||constrained<=budget);
    /* Keep the pressure allocation live while changing extension types
     * on the same sample storage. No stale camera axis or trigger. */
    for(unsigned n=0;n<64;n++){
        KPADStatus pad={0};const uint32_t *buttons=NULL;
        uint32_t down=0;float axes[4]={0},l=0,r=0;
        pad.extensionType=WPAD_EXT_CLASSIC;
        pad.classic.rightStick.x=1;pad.classic.hold=WPAD_CLASSIC_BUTTON_ZR;
        CHECK(hal_wii_controls(&pad,&buttons,&down,axes,&l,&r)&&axes[2]==1&&r==1);
        pad=(KPADStatus){0};pad.extensionType=WPAD_EXT_NUNCHUK;
        pad.nunchuk.stick.y=.5f;pad.nunchuk.hold=WPAD_BUTTON_Z;
        CHECK(hal_wii_controls(&pad,&buttons,&down,axes,&l,&r)&&axes[1]==.5f&&!axes[2]&&l==1&&!r);
        pad=(KPADStatus){0};pad.extensionType=WPAD_EXT_CORE;pad.acc.y=n&1?1.f:-1.f;
        CHECK(hal_wii_controls(&pad,&buttons,&down,axes,&l,&r)&&axes[0]==pad.acc.y&&
              !axes[1]&&!axes[2]&&!axes[3]&&!l&&!r);
    }
    unsigned expanded_chains=0;
    if(loaded){
        /* Both native layouts preserve all finite words and stop at the
         * last active lane. A NaN or infinity in any used lane rejects it. */
        float lanes[20]={-0.f,0x1.fffffep+127f,-0x1.fffffep+127f,1.f,-.25f};
        for(unsigned dim=2;dim<=4;dim++){
            uint32_t src[7]={0};float out[10];
            src[0]=0x3f800000;src[3]=0x40000000;src[dim]=0xffffffff;
            src[dim+1]=0x3f000000;src[dim+2]=0;
            CHECK(hal_hud_vertex(out,src,dim)&&out[0]==1.f&&out[3]==(dim==4?2.f:1.f)&&out[4]==.5f&&out[5]==0);
            src[dim+1]=0x7f800000;CHECK(!hal_hud_vertex(out,src,dim));
        }
        uint8_t native[80],corners[160];
        CHECK(hal_kelvin_sprite(corners,lanes));
        for(unsigned i=0;i<4;i++){
            float expected[10];memcpy(expected,lanes,sizeof expected);
            expected[4]=i==1||i==2;expected[5]=i>=2;
            CHECK(!memcmp(corners+40*i,expected,40));
        }
        lanes[3]=NAN;CHECK(!hal_kelvin_sprite(corners,lanes));lanes[3]=1.f;
        lanes[19]=NAN;
        memset(native,0xac,sizeof native);
        CHECK(hal_kelvin_store_vertex(native,lanes,10)&&!memcmp(native,lanes,40)&&native[40]==0xac);
        CHECK(!hal_kelvin_store_vertex(native,lanes,20));
        lanes[19]=.5f;
        CHECK(hal_kelvin_store_vertex(native,lanes,20)&&!memcmp(native,lanes,80));
        for(unsigned i=0;i<20;i++){
            float saved=lanes[i];
            lanes[i]=(i&1)?-INFINITY:INFINITY;
            CHECK(!hal_kelvin_store_vertex(native,lanes,20));
            lanes[i]=saved;
        }
        {
            _Alignas(4) uint16_t ids[]={5,65535,6,17,12},out[6]={0,0,0,0,0,0xface};
            hal_kelvin_rebase((uint8_t *)(out+1),ids+1,4,5,0);
            for(unsigned j=1;j<5;j++)CHECK(out[j]==ids[j]-5u);
            hal_kelvin_rebase((uint8_t *)out,ids,5,5,0);
            CHECK(out[0]==0&&out[1]==65530&&out[2]==1&&out[3]==12&&out[4]==7&&out[5]==0xface);
            hal_kelvin_rebase((uint8_t *)out,ids+2,3,6,65524);
            CHECK(out[0]==65524&&out[1]==65535&&out[2]==65530);
            hal_kelvin_rebase((uint8_t *)out,ids+1,3,5,1);
            CHECK(out[0]==65531&&out[1]==2&&out[2]==13);
            CHECK(hal_kelvin_dense_indices((uint8_t *)out,ids,5,65536,0));
            CHECK(!memcmp(out,ids,sizeof ids)&&out[5]==0xface);
            CHECK(!hal_kelvin_dense_indices((uint8_t *)out,ids,5,65535,0));
            CHECK(!hal_kelvin_dense_indices((uint8_t *)out,ids,5,65536,1));
            CHECK(hal_kelvin_dense_indices((uint8_t *)out,ids+2,3,18,65518));
            CHECK(out[0]==65524&&out[1]==65535&&out[2]==65530);
            _Alignas(4) uint16_t pair[2]={0,32767};
            CHECK(hal_kelvin_dense_indices((uint8_t *)out,pair,2,32768,32768));
            CHECK(out[0]==32768&&out[1]==65535);
            for(unsigned k=0;k<2;k++){
                pair[0]=pair[1]=0;
                pair[k]=9;
                CHECK(!hal_kelvin_dense_indices((uint8_t *)out,pair,2,9,0));
                pair[k]=32768;
                CHECK(!hal_kelvin_dense_indices((uint8_t *)out,pair,2,32768,0));
                CHECK(hal_kelvin_dense_indices((uint8_t *)out,pair,2,32769,0));
                pair[k]=65535;
                CHECK(!hal_kelvin_dense_indices((uint8_t *)out,pair,2,1,0));
            }
            CHECK(!hal_kelvin_dense_indices((uint8_t *)out,ids+1,1,99,0));
        }
        /* The matrix batch must match scalar clipping and the GX2 lane
         * order for compact, one-UV, two-UV and reflection draws. */
        {
            const float rows[16]={1,2,0,-.25f,0,1,-1,1,.5f,0,.25f,0,0,0,-1,0};
            float in[2][20];
            uint32_t source[40],actual[41];
            for(unsigned i=0;i<2;i++){
                for(unsigned k=0;k<20;k++)in[i][k]=(float)(i*20+k)/32.f;
                in[i][2]=i?2.f:-2.f;
            }
            memcpy(source,in,sizeof source);
            for(unsigned variant=0;variant<4;variant++){
                const unsigned words=variant?20:10,extra=variant>1?variant:0;
                const bool force=variant==1;
                actual[2*words]=0x12345678u;
                /* The raster shader consumes object-space positions with
                 * all other lanes identical to the CPU clip path. */
                CHECK(hal_kelvin_pack_matrix(actual,source,2,NULL,variant!=0,extra,force,HAL_PACK_PRIMARY));
                CHECK(actual[2*words]==0x12345678u);
                uint32_t object[40];
                memcpy(object,actual,2*words*sizeof *actual);
                CHECK(hal_kelvin_pack_matrix(actual,source,2,rows,variant!=0,extra,force,HAL_PACK_PRIMARY));
                CHECK(actual[2*words]==0x12345678u);
                for(unsigned i=0;i<2;i++){
                    float ref[20]={0};
                    hal_kelvin_clip(ref,rows,in[i]);
                    memcpy(ref+4,in[i]+8,8);
                    memcpy(ref+6,in[i]+4,16);
                    memcpy(ref+10,in[i]+10,4*extra);
                    memcpy(ref+16,in[i]+16,16);
                    if(force)ref[19]=1.f;
                    CHECK(!memcmp(actual+i*words,ref,4*words));
                    CHECK(!memcmp(object+i*words,in[i],16));
                    CHECK(!memcmp(object+i*words+4,ref+4,4*(words-4)));
                }
            }
            /* Full prefetch tile plus the single-record tail. Compare
             * every lane and both guard words for each fetch stride. */
            static uint32_t stream[65*20],packed[65*20+2];
            for(unsigned j=0;j<65;j++)memcpy(stream+20*j,source+20*(j&1),80);
            for(unsigned ext=0;ext<=1;ext++){
                unsigned words=ext?20:10;
                packed[0]=packed[65*words+1]=0xfeedc0de;
                CHECK(hal_kelvin_pack_matrix(packed+1,stream,64,rows,ext,0,false,HAL_PACK_PRIMARY));
                CHECK(hal_kelvin_pack_matrix(packed+1+64*words,stream+64*20,1,rows,ext,0,false,HAL_PACK_PRIMARY));
                CHECK(packed[0]==0xfeedc0de&&packed[65*words+1]==0xfeedc0de);
                bool exact=true;
                for(unsigned j=0;j<65;j++){
                    float ref[20]={0};
                    hal_kelvin_clip(ref,rows,in[j&1]);
                    memcpy(ref+4,in[j&1]+8,8);
                    memcpy(ref+6,in[j&1]+4,16);
                    memcpy(ref+16,in[j&1]+16,16);
                    if(memcmp(packed+1+j*words,ref,4*words))exact=false;
                }
                CHECK(exact);
            }
            /* Single-UV fog exports the fog vector but ignores UV1.
             * Poison the inactive lane and check both output vertices. */
            source[10]=0x7fc00000u;
            CHECK(hal_kelvin_pack_matrix(actual,source,2,rows,true,0,false,HAL_PACK_PRIMARY));
            for(unsigned i=0;i<2;i++){
                float ref[20]={0};
                hal_kelvin_clip(ref,rows,in[i]);
                memcpy(ref+4,in[i]+8,8);
                memcpy(ref+6,in[i]+4,16);
                memcpy(ref+16,in[i]+16,16);
                CHECK(!memcmp(actual+i*20,ref,sizeof ref));
            }
            source[39]=0x7f800000u;
            CHECK(!hal_kelvin_pack_matrix(actual,source,2,rows,true,0,false,HAL_PACK_PRIMARY));
            memcpy(source,in,sizeof source);
            for(unsigned mode=HAL_PACK_OPAQUE;mode<=HAL_PACK_DOUBLE;mode++){
                CHECK(hal_kelvin_pack_matrix(actual,source,2,rows,false,0,false,mode));
                for(unsigned i=0;i<2;i++){
                    float q[4];memcpy(q,actual+10*i+6,16);
                    for(unsigned k=0;k<3;k++)CHECK(q[k]==(mode==HAL_PACK_OPAQUE?1.f:2*in[i][4+k]));
                    CHECK(q[3]==(mode==HAL_PACK_DOUBLE?in[i][7]:(mode==HAL_PACK_DIFFUSE?1.f:0.f)));
                }
            }
            /* Exercise both W paths and prove that discarded lanes are
             * ignored while exported invalid values still reject the batch. */
            source[3]=0x3f800000u;
            source[23]=0xbf800000u;
            for(unsigned mode=0;mode<=HAL_PACK_DOUBLE;mode++){
                CHECK(hal_kelvin_pack_matrix(actual,source,2,rows,true,3,false,mode));
                for(unsigned i=0;i<2;i++){
                    float pos[4],ref[4];
                    memcpy(pos,source+20*i,16);
                    hal_kelvin_clip(ref,rows,pos);
                    CHECK(!memcmp(actual+20*i,ref,16));
                }
            }
            /* Distinguish both neighbours of unit W, signed zero and
             * negative W. An invalid W in the second vertex rejects both. */
            {
                const float translation[16]={0,0,0,1,0,0,0,-2,0,0,0,4,0,0,0,8};
                const uint32_t ws[]={0x3f7fffffu,0x3f800000u,0x3f800001u,
                                     0x80000000u,0xbf800000u};
                for(unsigned i=0;i<sizeof ws/sizeof *ws;i++){
                    source[23]=ws[i];
                    float pos[4],ref[4];
                    memcpy(pos,source+20,16);
                    hal_kelvin_clip(ref,translation,pos);
                    CHECK(hal_kelvin_pack_matrix(actual,source,2,translation,false,0,false,HAL_PACK_PRIMARY));
                    CHECK(!memcmp(actual+10,ref,16));
                }
                source[23]=0x7fc00000u;
                CHECK(!hal_kelvin_pack_matrix(actual,source,2,NULL,false,0,false,HAL_PACK_PRIMARY));
                CHECK(!hal_kelvin_pack_matrix(actual,source,2,rows,false,0,false,HAL_PACK_PRIMARY));
                source[23]=0x7f800000u;
                CHECK(!hal_kelvin_pack_matrix(actual,source,2,rows,true,0,false,HAL_PACK_PRIMARY));
                source[23]=0xbf800000u;
            }
            source[19]=0x7fc00000u;
            CHECK(hal_kelvin_pack_matrix(actual,source,2,rows,true,0,true,HAL_PACK_PRIMARY));
            CHECK(!hal_kelvin_pack_matrix(actual,source,2,rows,true,0,false,HAL_PACK_PRIMARY));
            source[19]=0;
            source[4]=0x7f7fffffu;
            CHECK(!hal_kelvin_pack_matrix(actual,source,2,rows,false,0,false,HAL_PACK_DOUBLE));
            CHECK(hal_kelvin_pack_matrix(actual,source,2,rows,false,0,false,HAL_PACK_OPAQUE));
            source[4]=0;
            source[32]=0x7fc00000u;
            CHECK(hal_kelvin_pack_matrix(actual,source,2,rows,true,2,false,HAL_PACK_PRIMARY));
            CHECK(!hal_kelvin_pack_matrix(actual,source,2,rows,true,3,false,HAL_PACK_PRIMARY));
            source[27]=0xff800000u;
            CHECK(!hal_kelvin_pack_matrix(actual,source,2,rows,false,0,false,HAL_PACK_PRIMARY));
        }
        /* Pitched and Morton inputs, with asymmetric channels and alpha. */
        static const uint8_t packed[][7]={
            {5,0x00,0xf8,255,0,0,255},{0x11,0xe0,0x07,0,255,0,255},
            {0x11,0x1f,0,0,0,255,255},{2,0,0xfc,255,0,0,255},
            {0x10,31,0,0,0,255,0},{4,0x32,0x81,17,51,34,136},
            {0x1d,0x12,0xaf,255,17,34,170},{0x1a,0x73,0xab,115,115,115,171}};
        for(unsigned i=0;i<sizeof packed/sizeof packed[0];i++){
            uint8_t out[4];const uint8_t *in=packed[i];
            CHECK(hal_kelvin_unpack(nv2a_tex_linear_twin(in[0]),in+1,out)&&!memcmp(out,in+3,4));
        }
        const uint8_t bgra[]={0x11,0x22,0x33,0x44},expected[]={0x33,0x22,0x11,0x44};
        uint8_t dst[4];HalTexImage image={HAL_TEX_BGRA8,1,1,bgra,4,0};
        CHECK(hal_tex_copy_morton(&image,dst,4,4)&&!memcmp(dst,expected,4));
        CHECK(hal_tex_copy_linear(&image,dst,4,4)&&!memcmp(dst,expected,4));
        float bm[4];
        hal_kelvin_bump_matrix(bm,(const uint32_t[]){0x3f000000,0,0x3f000000,0});
        CHECK(bm[0]==.5f&&bm[1]==0.f&&bm[2]==0.f&&bm[3]==.5f);
        hal_kelvin_bump_matrix(bm,(const uint32_t[]){0x3f000000,0xbe800000,0x3e000000,0x3f800000});
        CHECK(bm[0]-bm[2]==-.5f&&bm[1]-bm[3]==-.375f);
        /* Verify actual GX2 memory, not just the format selector. BC2/3
         * store alpha before their LE color endpoints. Check right edges,
         * both rows and every sub-block tail down to 1x1. */
        const HalTexFormat family[]={HAL_TEX_BC1,HAL_TEX_BC2,HAL_TEX_BC3};
        for(unsigned k=0;k<3;k++){
            HalGX2Texture upload={0};
            HalTexMipLevel levels[5];
            uint8_t blocks[5][128];
            unsigned bytes=k?16:8;
            for(unsigned i=0;i<5;i++){
                unsigned w=16>>i,h=i<4?8>>i:1,n=((w+3)/4)*((h+3)/4);
                for(unsigned b=0;b<n;b++){
                    uint8_t *p=blocks[i]+b*bytes;
                    memset(p,0x80+i+b,bytes);
                    p+=bytes-8;
                    p[0]=0x10;p[1]=0x84; /* neutral 565 */
                    p[2]=b;p[3]=0xf8;   /* red, distinct from blue */
                }
                levels[i]=(HalTexMipLevel){{family[k],w,h,blocks[i],n*bytes,((w+3)/4)*bytes},false};
            }
            CHECK(hal_gx2_texture_create_mips(&upload,levels,5,true));
            if(upload.valid){
                GX2Surface *surface=&upload.texture.surface;
                CHECK(surface->mipLevels==5&&surface->pitch>=4);
                for(unsigned i=0;i<5;i++){
                    const uint8_t *dst=i?(const uint8_t *)surface->mipmaps+(i==1?0:surface->mipLevelOffset[i-1]):surface->image;
                    CHECK(!memcmp(dst,blocks[i],levels[i].image.row_bytes));
                    if(!i)CHECK(!memcmp(dst+surface->pitch*bytes,blocks[0]+4*bytes,4*bytes));
                }
                hal_gx2_texture_destroy(&upload);
            }
            hal_gx2_expand_bc_uploads(true);
            CHECK(hal_gx2_texture_create_mips(&upload,levels,5,true));
            if(upload.valid){
                GX2Surface *surface=&upload.texture.surface;
                bool expanded=surface->format==GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8&&surface->mipLevels==5;
                CHECK(expanded);
                if(expanded)expanded_chains++;
                for(unsigned i=0;i<5;i++){
                    const uint8_t *dst=i?(const uint8_t *)surface->mipmaps+(i==1?0:surface->mipLevelOffset[i-1]):surface->image;
                    uint8_t expected[16*8*4];
                    unsigned pitch=levels[i].image.width*4;
                    CHECK(hal_tex_expand_bc(&levels[i].image,expected,sizeof expected,pitch)&&!memcmp(dst,expected,pitch));
                }
                hal_gx2_texture_destroy(&upload);
            }
            hal_gx2_expand_bc_uploads(false);
            memset(prepared_base,0x5d+k,sizeof prepared_base);
            prepared_requests=0;
            hal_gx2_set_bc_provider(lookup_base);
            CHECK(hal_gx2_texture_create_mips(&upload,levels,5,true));
            hal_gx2_set_bc_provider(NULL);
            if(upload.valid){
                GX2Surface *surface=&upload.texture.surface;
                CHECK(surface->format==GX2_SURFACE_FORMAT_UNORM_R8_G8_B8_A8);
                CHECK(prepared_requests==5&&upload.prepared_levels==1);
                for(unsigned row=0;row<8;row++)
                    CHECK(!memcmp((uint8_t *)surface->image+row*4*surface->pitch,prepared_base,64));
                uint8_t fallback[8*4*4];
                CHECK(hal_tex_expand_bc(&levels[1].image,fallback,sizeof fallback,32)&&
                      !memcmp(surface->mipmaps,fallback,32));
                hal_gx2_texture_destroy(&upload);
            }
        }
        /* RGB565 red/blue endpoints and all eight alpha selectors. */
        uint8_t bc[16]={255,0,0x88,0xc6,0xfa,0x88,0xc6,0xfa,0,248,31,0,0xe4,0xe4,0xe4,0xe4};
        uint8_t pixels[80];memset(pixels,0x5a,sizeof pixels);
        HalTexImage compressed={HAL_TEX_BC3,4,4,bc,sizeof bc,16};
        CHECK(hal_tex_expand_bc(&compressed,pixels,sizeof pixels,20));
        CHECK(pixels[0]==255&&pixels[2]==0&&pixels[3]==255&&pixels[6]==255&&pixels[7]==0);
        CHECK(pixels[8]==170&&pixels[10]==85&&pixels[11]==218&&pixels[75]==36&&pixels[76]==0x5a);
        bc[0]=0;bc[1]=200;
        CHECK(hal_tex_expand_bc(&compressed,pixels,sizeof pixels,20)&&pixels[11]==40&&pixels[71]==0&&pixels[75]==255);
        compressed.format=HAL_TEX_BC2;bc[0]=0xf3;
        CHECK(hal_tex_expand_bc(&compressed,pixels,sizeof pixels,20)&&pixels[3]==51&&pixels[7]==255);
        compressed=(HalTexImage){HAL_TEX_BC1,3,1,bc+8,8,8};
        bc[8]=0;bc[9]=0;bc[12]=3;
        CHECK(hal_tex_expand_bc(&compressed,pixels,12,12)&&pixels[3]==0&&pixels[7]==255);
        CHECK(!hal_tex_expand_bc(&compressed,pixels,11,12));
        {
            const uint8_t blocks[16]={0,248,224,7,228,228,228,228,31,0,0,0,0,0,0,0};
            HalTexImage pair={HAL_TEX_BC1,5,2,blocks,sizeof blocks,16};
            uint8_t row[44];memset(row,0xa5,sizeof row);
            const uint8_t colors[20]={255,0,0,255,0,255,0,255,170,85,0,255,85,170,0,255,0,0,255,255};
            CHECK(hal_tex_expand_bc(&pair,row+1,42,22));
            CHECK(!memcmp(row+1,colors,20)&&!memcmp(row+23,colors,20));
            CHECK(row[0]==0xa5&&row[21]==0xa5&&row[22]==0xa5&&row[43]==0xa5);
        }
        compressed.length=7;
        CHECK(!hal_tex_expand_bc(&compressed,pixels,12,12));
        GX2Sampler hud={0},ref={0};
        hal_kelvin_xy_filter(&hud,0x01020000);
        GX2InitSamplerXYFilter(&ref,GX2_TEX_XY_FILTER_MODE_POINT,GX2_TEX_XY_FILTER_MODE_LINEAR,GX2_TEX_ANISO_RATIO_NONE);
        CHECK(!memcmp(&hud,&ref,sizeof hud));
    }
    if(loaded){
        /* Load every linked pair under MEM2 pressure, including the larger
         * seven-stream fetch shaders. Verify the actual mappings and tails. */
        for(unsigned n=0;n<NV2A_GSH_COUNT+5;n++){
            WHBGfxShaderGroup group={0};
            bool ready=n<2?hal_xr_matrix_load(&group,n==1):
                n==2?hal_xr_projected_load(&group):n==3?hal_xr_lighting_load(&group):
                n==4?hal_xr_skin_load(&group):hal_xr_four_shader_load(&group,n-4);
            CHECK(ready&&group_ok(&group));
            if(ready)hal_xr_shader_free(&group);
            CHECK(!group.vertexShader&&!group.pixelShader&&!group.fetchShaderProgram);
        }
        for(unsigned extended=0;extended<2;extended++){
            WHBGfxShaderGroup group={0};
            bool ready=hal_xr_raster_load(&group,extended);
            CHECK(ready&&group_ok(&group));
            if(ready){
                const GX2UniformBlock *block=GX2GetVertexUniformBlock(group.vertexShader,"LightingBlock");
                CHECK(block&&block->size==256&&block->offset==0);
                CHECK(group.numAttributes==(extended?7:3));
                hal_xr_shader_free(&group);
            }
        }
        struct nv2a_pb_vsh rear={
            .shader_set=1,.shader_prog=0x21,.rc_set=1,.rc_ctl=0x11102,
            .rc_fcw0=0xc00,.rc_fcw1=0x1c80,
            .rc_cicw={0xc8d80000,0xc9d9cc39},.rc_aicw={0,0xc9d9cc39},
            .rc_cocw={0xc0,0xc00},.rc_aocw={0,0xc00}};
        CHECK(nv2a_wiiu_four_variant(&rear)==27&&nv2a_wiiu_units(27)==2);
        struct nv2a_pb_vsh overlay={
            .shader_set=1,.shader_prog=1,.rc_set=1,.rc_ctl=1,
            .rc_fcw0=0xc,.rc_fcw1=0x1c80,
            .rc_cicw={0x08040000},.rc_aicw={0x14200000},
            .rc_cocw={0x10c00},.rc_aocw={0xc00}};
        CHECK(nv2a_wiiu_four_variant(&overlay)==28&&nv2a_wiiu_units(28)==1);
        overlay.rc_aicw[0]=0x14180000;
        CHECK(nv2a_wiiu_four_variant(&overlay)!=28);
        rear.rc_aicw[1]^=1;
        CHECK(!nv2a_wiiu_four_variant(&rear));
        HalXrNvConfig cfg={.probe_frames=true,.read=read_guest,.read_span=guest_span,.width=640,.height=480,.shader=&shader};
        CHECK(hal_xr_nv2a_register(&cfg));CHECK(hooks&&hooks->on_draw&&hooks->on_clear&&hooks->on_flip);
        CHECK(hal_xr_scene_matrix(shader.vertexShader)&&!hal_xr_scene_matrix(direct));
        CHECK(scene_words(shader.vertexShader)&&!scene_words(direct));
        CHECK(!hal_xr_stream80_reserve(65537,3)&&!hal_xr_stream32_reserve(0,3));
        uint32_t *ext_preview=hal_xr_stream80_reserve(9,12);
        CHECK(ext_preview&&((uintptr_t)ext_preview%GX2_VERTEX_BUFFER_ALIGNMENT)==0);
        CHECK(hal_xr_stream32_reserve(9,12)==ext_preview);
        CHECK(hal_xr_stream80_reserve(9,12)==ext_preview);
        g.clip_w=640;g.clip_h=480;g.color_offset=16;g.format=0x20;
        VertexAttr attrs[16]={0};attrs[0]=(VertexAttr){0,2,4,16};
        float xyz[3][4]={{100,100,0,1},{500,100,0,1},{100,400,0,1}};
        for(unsigned i=0;i<3;i++)for(unsigned j=0;j<4;j++)putf(i*16+j*4,xyz[i][j]);
        uint16_t idx[]={0,1,2};struct nv2a_pb_draw d={.prim=NV_PRIM_TRIANGLES,.attr=attrs,.idx=idx,.idx_count=3};
        /* Direct final combiner V0*1 and V0 alpha. Compare to actual evaluator. */
        v.rc_set=1;v.rc_fcw0=0x04200000;v.rc_fcw1=0x00001400;
        Nv2aCombiner rc={.final0=v.rc_fcw0,.final1=v.rc_fcw1};float col[4]={.2f,.4f,.6f,.8f},zero[4]={0},tex[4][4]={{0}},out[4];
        nv2a_rc_eval(&rc,col,zero,zero,tex,out);CHECK(fabsf(out[0]-.2f)<.001f&&fabsf(out[3]-.8f)<.001f);
        /* The first diagnostic presentation creates the single white pixel.
         * Neither the second clear nor subsequent geometry may recreate it. */
        HalDisplayState state=hal_display_init();
        unsigned textures=texture_allocations;
        mirror_test=true;
        for(unsigned i=0;i<2;i++){
            hooks->on_clear(0xf0);hooks->on_flip(16,2560);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            CHECK(quad_probes==1&&texture_allocations==textures+1);
        }
        mirror_test=false;
        CHECK(mirrors>0);
        CHECK(scene_words(shader.vertexShader)&&!scene_words(direct));
        CHECK(preparations==2&&draw_starts==0&&texture_allocations==textures+1);
        hooks->on_clear(0xf0);hooks->on_draw(&d);
        CHECK(hal_xr_nv2a_stats().accepted==1);
        hooks->on_flip(16,2560);
        HalXrNvStats s=hal_xr_nv2a_stats();CHECK(s.accepted==1&&s.frames==3&&s.rejected==0);
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        CHECK(preparations==3&&draw_completions==1&&texture_allocations==textures+1);
        hooks->on_draw(&d);hooks->on_flip(16,2560);
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        CHECK(preparations==4&&draw_completions==2&&texture_allocations==textures+1);
        CHECK(present_results==4&&hal_xr_nv2a_stats().probe_attempts==0);
        CHECK(quad_probes==1&&quad_controls==1); /* before geometry probe 8 */
        /* Observe actual converted GX2 base levels, including palette
         * lookup. Use distinct channels so a double swap cannot pass. */
        float rgba[4];nv2a_rc_unpack(0x7fe14315u,rgba);
        CHECK(rgba[0]==225/255.f&&rgba[1]==67/255.f&&rgba[2]==21/255.f&&rgba[3]==127/255.f);
        /* The sunlit pass must retain T0 contrast at close range.
         * A fully fogged pair must converge to the ABGR fog color. */
        {
            Nv2aCombiner world={.control=0x11102,.stage_program=1,
                .color_icw={0xc8c40000,0xdcc120cc},.alpha_icw={0xd8d41010},
                .color_ocw={0x100c0,0xc00},.alpha_ocw={0xc0},
                .final0=0x130c0300,.final1=0x1c80};
            float fog[4]={111/255.f,91/255.f,69/255.f,1},base[4]={.5f,.5f,.5f,1};
            float samples[4][4]={{0,0,0,1}},pixel[4];
            /* At this sunlit road sample an unswapped 0x00fde4ac drives
             * R/G negative and a 127/255 bloom weight becomes a NaN. */
            float factor[4];uint32_t upload[4];
            nv2a_rc_unpack(0x7ffde4ac,factor);
            hal_nv2a_pixel_constants(upload,factor,4);
            const uint8_t le[]={0xfe,0xfd,0x7d,0x3f,0xe5,0xe4,0x64,0x3f,
                                0xad,0xac,0x2c,0x3f,0xff,0xfe,0xfe,0x3e};
            CHECK(!memcmp(upload,le,sizeof le));
            world.factor0[1]=0x00fde4ac;
            float pavement[]={86/255.f,82/255.f,75/255.f,28/255.f};
            float near[4][4]={{12/31.f,24/63.f,11/31.f,.5f}};
            nv2a_rc_eval(&world,pavement,zero,fog,near,pixel);
            CHECK(pixel[0]>.30f&&pixel[0]<.33f&&pixel[1]>.27f&&pixel[1]<.31f&&pixel[2]>.22f&&pixel[2]<.27f);
            world.factor0[1]=0;
            for(unsigned j=0;j<3;j++){
                fog[3]=1.f-.5f*j;
                for(unsigned u=0;u<2;u++){
                    samples[0][0]=u?.75f:.125f;
                    nv2a_rc_eval(&world,base,zero,fog,samples,pixel);
                    CHECK(fabsf(pixel[0]-(samples[0][0]*fog[3]+fog[0]*(1.f-fog[3])))<1e-5f);
                }
            }
        }
        /* One general stage multiplies V0 by T0, including alpha. */
        attrs[9]=(VertexAttr){64,2,2,8};guest[128]=64;guest[129]=128;guest[130]=255;guest[131]=128;
        g.tex=(Texture){.offset=128,.width=1,.height=1,.pitch=4,.color=0x12,.valid=1,.addr_u=3,.addr_v=2};
        v.rc_ctl=1;v.rc_cicw[0]=0x04080000;v.rc_aicw[0]=0x14180000;v.rc_cocw[0]=v.rc_aocw[0]=0xc0;
        v.rc_fcw0=0x0c200000;v.rc_fcw1=0x00001c00;
        rc=(Nv2aCombiner){.control=1,.final0=v.rc_fcw0,.final1=v.rc_fcw1};
        rc.color_icw[0]=v.rc_cicw[0];rc.alpha_icw[0]=v.rc_aicw[0];rc.color_ocw[0]=rc.alpha_ocw[0]=0xc0;
        tex[0][0]=.5f;tex[0][1]=.25f;tex[0][2]=1;tex[0][3]=.5f;
        nv2a_rc_eval(&rc,col,zero,zero,tex,out);CHECK(fabsf(out[0]-.1f)<.001f&&fabsf(out[3]-.4f)<.001f);
        hooks->on_draw(&d);hooks->on_flip(16,2560);s=hal_xr_nv2a_stats();CHECK(s.accepted==3&&s.frames==5&&s.rejected==0);
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        CHECK(probe_count==1&&strstr(probes[0],"r=255 g=128 b=64"));
        /* Queue two generations of a movie at the same guest address.
         * Neither draw may use the ordinary single-texture cache. */
        {
            Texture old=g.tex;
            uint8_t y[16]={16,235,81,145},u[4]={90,128,128,128},vplane[4]={240,128,128,128};
            const uint8_t *planes[]={y,u,vplane};
            g.tex.offset=4096;g.tex.width=g.tex.height=4;g.tex.pitch=16;
            HalXrNvStats prior=hal_xr_nv2a_stats();
            CHECK(!hal_xr_yuv420_publish(4096,3,4,12,planes));
            for(unsigned k=0;k<2;k++){
                y[0]=k?235:16;
                CHECK(!hal_xr_yuv420_consumed(640,352));
                CHECK(hal_xr_yuv420_publish(0xf0001000,4,4,16,planes));
                hooks->on_draw(&d);
            }
            hooks->on_flip(16,2560);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            s=hal_xr_nv2a_stats();
            CHECK(s.yuv_draws_presented==prior.yuv_draws_presented+2&&!s.render_errors);
            CHECK(s.texture_uploads==prior.texture_uploads);
            g.tex=old;
        }
        /* Refresh a retired movie allocation without changing its
         * texture descriptor or writing outside the exact pitch. */
        {
            static uint8_t rgba[256*4*4];
            HalTexImage image={HAL_TEX_RGBA8,256,4,rgba,sizeof rgba,1024};
            HalGX2Texture view={0};
            CHECK(hal_gx2_texture_create(&view,&image,false));
            if(view.valid){
                void *storage=view.texture.surface.image;
                memset(rgba,0x71,sizeof rgba);
                CHECK(!hal_gx2_refresh_linear(&view,rgba,sizeof rgba-1));
                CHECK(hal_gx2_refresh_linear(&view,rgba,sizeof rgba));
                CHECK(view.texture.surface.image==storage&&!memcmp(storage,rgba,sizeof rgba));
                hal_gx2_texture_destroy(&view);
            }
        }
        /* Native target, pillarboxed display and a partial, scaled clip. */
        {
            HalNvDrawState clip={.source_w=640,.source_h=480,.clip_w=640,.clip_h=480};
            HalNvRect view=hal_nv2a_fit_480(1280,720);
            HalNvRect box=hal_nv2a_scissor(&clip,view);
            CHECK(box.x==160&&box.y==0&&box.w==960&&box.h==720);
            clip.clip_x=41;clip.clip_y=9;clip.clip_w=80;clip.clip_h=25;
            box=hal_nv2a_scissor(&clip,(HalNvRect){0,0,640,480});
            CHECK(box.x==41&&box.y==9&&box.w==80&&box.h==25);
            box=hal_nv2a_scissor(&clip,view);
            CHECK(box.x==221&&box.y==13&&box.w==121&&box.h==38);
            box=hal_nv2a_scissor(&clip,(HalNvRect){0,0,1280,720});
            CHECK(box.x==82&&box.y==13&&box.w==160&&box.h==38);
            clip=(HalNvDrawState){.guest_clip=true,.source_w=640,.source_h=480,
                                  .clip_w=640,.clip_y=16,.clip_h=448};
            CHECK(hal_nv2a_safe_area(&clip));
            CHECK(fabsf(hal_nv2a_present_v(0,true)*720-24)<.001f);
            CHECK(fabsf(hal_nv2a_present_v(1,true)*1080-1044)<.001f);
            CHECK(hal_nv2a_present_v(.5f,true)==.5f);
            CHECK(hal_nv2a_present_v(0,false)==0 && hal_nv2a_present_v(1,false)==1);
            clip.clip_y=0; CHECK(!hal_nv2a_safe_area(&clip));
            clip.clip_h=480; CHECK(!hal_nv2a_safe_area(&clip));
            CHECK(hal_rear_target());
            float rear[16],pos[3]={1,0,8},q[4];
            CHECK(!hal_rear_camera(rear,0,pos));
            CHECK(hal_rear_camera(rear,0x8001u,pos));
            hal_kelvin_clip(q,rear,(float[4]){1,1.55f,-4,1});
            CHECK(q[0]==0&&q[1]==0&&q[2]>0&&q[2]<q[3]);
            hal_kelvin_clip(q,rear,(float[4]){1,1.55f,12,1});
            CHECK(q[3]<0);
            /* A reflected texture cannot supply the pose or depth. */
            HalRearTransform basis;
            float scene[16]={1,0,0,-1,0,2,0,0,0,0,1,-8,0,0,1,-8};
            CHECK(hal_rear_basis(&basis,rear,scene));
            float obj[16],xyz[4]={2,0,-3,1},world[4];
            hal_rear_object(obj,&basis,scene);
            hal_kelvin_clip(world,rear,xyz);
            hal_kelvin_clip(q,obj,xyz);
            for(unsigned k=0;k<4;k++)CHECK(fabsf(q[k]-world[k])<1.e-5f);
            float quad[40]={0};
            quad[0]=-.5f;quad[1]=.5f;quad[3]=2.f;quad[4]=.25f;
            quad[20]=.5f;quad[21]=-.5f;
            hal_rear_sprite(&basis,quad);
            CHECK(quad[3]!=0&&quad[3]==quad[23]&&quad[4]==.25f);
            CHECK(fabsf((quad[20]-quad[0])/quad[3]-.5f)<1.e-5f);
            CHECK(fabsf((quad[1]-quad[21])/quad[3]-.5f)<1.e-5f);
            memset(scene,0,sizeof scene);
            CHECK(!hal_rear_basis(&basis,rear,scene));
            HalNvVertexKey vert={0};
            float mvp[16]={0},light[48]={0};
            CHECK(hal_nv2a_vertex_update(&vert,false,mvp,NULL));
            CHECK(!hal_nv2a_vertex_update(&vert,true,mvp,NULL));
            CHECK(hal_nv2a_vertex_update(&vert,true,mvp,light));
            CHECK(!hal_nv2a_vertex_update(&vert,true,mvp,light));
            light[47]=1.f;
            CHECK(hal_nv2a_vertex_update(&vert,true,mvp,light));
            mvp[15]=-0.f; /* Bitwise key, including signed zero. */
            CHECK(hal_nv2a_vertex_update(&vert,true,mvp,light));
            CHECK(hal_nv2a_vertex_update(&vert,false,mvp,light));
            CHECK(!hal_nv2a_vertex_update(&vert,true,NULL,NULL));
            CHECK(hal_nv2a_vertex_update(&vert,true,mvp,light));
            HalNvPixelKey key={0};
            float values[19*4]={0};
            CHECK(hal_nv2a_pixel_update(&key,false,values));
            CHECK(!hal_nv2a_pixel_update(&key,true,values));
            static HalNvUniformIndex ring;
            unsigned bucket=hal_nv2a_bucket(mvp,light);
            CHECK(!hal_nv2a_uniform_lookup(&ring,bucket,mvp,light));
            hal_nv2a_uniform_publish(&ring,bucket,0,mvp,light);
            CHECK(hal_nv2a_uniform_lookup(&ring,bucket,mvp,light)==1);
            light[19]=-0.f;
            CHECK(!hal_nv2a_uniform_lookup(&ring,bucket,mvp,light));
            light[19]=0.f;
            CHECK(hal_nv2a_uniform_lookup(&ring,bucket,mvp,light)==1);
            hal_nv2a_uniform_retire(&ring);
            CHECK(!hal_nv2a_uniform_lookup(&ring,bucket,mvp,light));
            bucket=hal_nv2a_bucket(NULL,values);
            hal_nv2a_uniform_publish(&ring,bucket,2047,NULL,values);
            CHECK(hal_nv2a_uniform_lookup(&ring,bucket,NULL,values)==2048);
            values[61]=42.f;
            CHECK(!hal_nv2a_uniform_lookup(&ring,bucket,NULL,values));
            values[61]=0.f;
            hal_nv2a_uniform_retire(&ring);
            CHECK(!hal_nv2a_uniform_lookup(&ring,bucket,NULL,values));
            values[19*4-1]=1.f;
            CHECK(hal_nv2a_pixel_update(&key,true,values));
            CHECK(hal_nv2a_pixel_update(&key,false,values)); /* shader or context reset */
            CHECK(!hal_nv2a_pixel_update(&key,true,NULL));
            CHECK(hal_nv2a_pixel_update(&key,true,values));
        }
        /* Four draws share one GPU offset. An interior byte changes in
         * this dynamic linear image, so the next draw must force upload. */
        g.tex.width=g.tex.height=4;g.tex.pitch=16;memset(guest+128,0xff,64);
        HalXrNvStats tex_before=hal_xr_nv2a_stats();
        hooks->on_draw(&d);hooks->on_draw(&d);
        guest[129]=0x40;g.clip_x=10;g.clip_w=620;hooks->on_draw(&d);
        g.clip_x=0;g.clip_w=640;hooks->on_draw(&d);hooks->on_flip(16,2560);
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        s=hal_xr_nv2a_stats();CHECK(s.texture_uploads==tex_before.texture_uploads+2);
        CHECK(s.texture_hits==tex_before.texture_hits+2&&s.texture_refreshes==tex_before.texture_refreshes+1);CHECK(s.texture_snapshot_hits==tex_before.texture_snapshot_hits+2);
        CHECK(s.draws_presented==tex_before.draws_presented+4&&!s.render_errors);
        CHECK(s.arena_draws==tex_before.arena_draws+4);
        CHECK(s.arena_flushes==tex_before.arena_flushes+1);
        CHECK(s.attrib_binds==tex_before.attrib_binds+1);
        /* Force a run boundary after a small previous frame and multiple
         * bounded fetch views. Rebinding must stay well below draw count. */
        HalXrNvStats small=s;
        for(unsigned i=0;i<400;i++)hooks->on_draw(&d);
        hooks->on_flip(16,2560);
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        s=hal_xr_nv2a_stats();
        CHECK(s.arena_draws==small.arena_draws+400&&s.draws_presented==small.draws_presented+400);
        CHECK(s.arena_flushes==small.arena_flushes+2);
        CHECK(s.attrib_binds>small.attrib_binds+1&&s.attrib_binds<=small.attrib_binds+8);
        CHECK(!s.queue_overflow&&!s.render_errors&&!s.dropped);
        g.tex.width=g.tex.height=1;g.tex.pitch=4;
        {
            Texture saved=g.tex;
            const unsigned formats[]={0x06,0x07,0x1e,0x0b,0x05,0x11};
            for(unsigned j=0;j<6;j++){
                unsigned addr=0x4000+j*64;
                const uint8_t bytes[]={21,67,225,127};
                memcpy(guest+addr,bytes,4);
                g.tex=(Texture){.offset=addr,.width=1,.height=1,.color=formats[j],
                      .addr_u=3,.addr_v=3,.valid=1,.pitch=4};
                if(j==3){
                    guest[addr]=1;g.tex.palette=0x6000;g.tex.pal_len=32;
                    memcpy(guest+0x6004,bytes,4);
                }else if(j>=4){
                    guest[addr]=j==4?0:31;guest[addr+1]=j==4?248:0;
                    g.tex.pitch=2;
                }
                unsigned seen=probe_count;
                hooks->on_draw(&d);hooks->on_flip(16,2560);
                CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
                CHECK(probe_count==seen+1&&strstr(probes[seen],j<4?"r=225 g=67 b=21":
                      j==4?"r=255 g=0 b=0":"r=0 g=0 b=255"));
            }
            g.tex=saved;s=hal_xr_nv2a_stats();
        }
        /* A glyph edge with the same atlas and opposite MAG filters must
         * produce independent sampler bindings, even on a snapshot hit. */
        HalXrNvStats hud_before=s;
        g.tex.width=2;g.tex.pitch=8;guest[131]=0;guest[135]=255;
        g.tex.filter=0x01020000;hooks->on_draw(&d);
        g.tex.filter=0x02020000;hooks->on_draw(&d);hooks->on_flip(16,2560);
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        s=hal_xr_nv2a_stats();
        CHECK(s.texture_uploads==hud_before.texture_uploads+2&&s.draws_presented==hud_before.draws_presented+2);
        g.tex.filter=0;g.tex.width=1;g.tex.pitch=4;
        /* 8x4, 4x2, 2x1, 1x1 in guest Morton order. Vary only an
         * index in mip 1 or a palette entry referenced by the final texel. */
        {
            Texture saved=g.tex;
            const unsigned formats[]={0x0b,5,6,7};
            const uint8_t colors[]={21,67,225,255, 200,64,5,255, 86,86,86,255};
            memcpy(guest+0x91000,colors,sizeof colors);
            for(unsigned i=0;i<4;i++){
                unsigned addr=0x90000+256*i,bpp=i==0?1:i==1?2:4;
                memset(guest+addr,0,43*bpp);
                if(i==0)guest[addr+42]=1;
                g.tex=(Texture){.offset=addr,.width=8,.height=4,.color=formats[i],
                    .valid=1,.addr_u=3,.addr_v=2,.filter=0x02042000,
                    .palette=0x91000,.pal_len=32};
                tex_regs[1]=0x02340029|(formats[i]<<8);tex_regs[3]=0x4003ffc0;
                HalXrNvStats initial=hal_xr_nv2a_stats();
                if(i==0)test_epoch=1;
                hooks->on_draw(&d);hooks->on_draw(&d);
                if(i==0){
                    CHECK(p8_reads==1&&p8_spans==1);
                    /* A new walk revalidates every mip. Swapping the palette
                     * within that walk changes the key without touching indices. */
                    test_epoch++;
                    hooks->on_draw(&d);
                    CHECK(p8_reads==1&&p8_spans==2);
                    memcpy(guest+0x92000,guest+0x91000,128);
                    g.tex.palette=0x92000;guest[0x92004]^=0x7f;hooks->on_draw(&d);
                    CHECK(p8_reads==2);
                    test_epoch=0;
                }
                guest[addr+35*bpp]=i==0?2:31;
                hooks->on_draw(&d);hooks->on_flip(16,2560);
                CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
                s=hal_xr_nv2a_stats();
                if(i==0)CHECK(p8_reads==3);
                CHECK(s.texture_uploads==initial.texture_uploads+(i==0?3:2));
                CHECK(s.texture_hits==initial.texture_hits+(i==0?2:1)&&s.texture_snapshot_hits==initial.texture_snapshot_hits+(i==0?2:1));
                CHECK(s.draws_presented==initial.draws_presented+(i==0?5:3)&&!s.render_errors&&!s.rejected);
                if(i==0){
                    hooks->on_draw(&d);hooks->on_flip(16,2560);
                    CHECK(p8_reads==3);
                    CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
                    CHECK(hal_xr_nv2a_stats().texture_uploads==s.texture_uploads);
                    guest[0x92008]^=1;
                    hooks->on_draw(&d);hooks->on_flip(16,2560);
                    CHECK(p8_reads==4);
                    CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
                    CHECK(hal_xr_nv2a_stats().texture_uploads==s.texture_uploads+1);
                }
            }
            g.tex=saved;tex_regs[1]=tex_regs[3]=0;
        }
        /* A BC3 chain has 256 level-zero bytes and 64 mip bytes.
         * A second draw in one walk must not read it again. A change in
         * the unsampled mip interior after a write must still upload. */
        {
            Texture saved=g.tex;
            HalXrNvStats initial=hal_xr_nv2a_stats();
            g.tex=(Texture){.offset=BC_BASE,.width=16,.height=16,.color=0x0f,
                            .valid=1,.addr_u=3,.addr_v=2,.filter=0x02042000};
            tex_regs[1]=0x04420f29;tex_regs[3]=0x4003ffc0;
            test_epoch=1;
            hooks->on_draw(&d);
            bc_window=1;test_epoch++; /* unrelated notifier */
            hooks->on_draw(&d);
            CHECK(bc_reads==1&&bc_queries==1);
            guest[BC_BASE+267]^=1;
            bc_window=2;test_epoch++;
            hooks->on_draw(&d);hooks->on_draw(&d);
            CHECK(bc_reads==3&&bc_queries==2);
            bc_window=0;
            hooks->on_flip(16,2560);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            s=hal_xr_nv2a_stats();
            CHECK(s.texture_uploads==initial.texture_uploads+2&&s.texture_hits==initial.texture_hits+2);
            CHECK(s.texture_snapshot_hits==initial.texture_snapshot_hits+2);
            CHECK(s.draws_presented==initial.draws_presented+4&&!s.render_errors&&!s.rejected);
            /* Pin the matching immutable BC chain, then mutate a mip
             * before presentation. Both queued versions must survive. */
            map_bc=true;
            test_epoch++;hooks->on_draw(&d);hooks->on_flip(16,2560);
            CHECK(bc_reads==3);
            guest[BC_BASE+289]^=1;
            test_epoch++;hooks->on_draw(&d);hooks->on_flip(16,2560);
            CHECK(bc_reads==4);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            CHECK(hal_xr_nv2a_stats().texture_uploads==s.texture_uploads);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            CHECK(hal_xr_nv2a_stats().texture_uploads==s.texture_uploads+1);
            /* Same hash bucket as BC_BASE. Both sources must remain
             * addressable, including the older BC3 mip tail. */
            g.tex.offset=0x12b080;
            test_epoch++;hooks->on_draw(&d);hooks->on_flip(16,2560);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            g.tex.offset=BC_BASE;
            test_epoch++;hooks->on_draw(&d);hooks->on_flip(16,2560);
            CHECK(bc_reads==4);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            /* A second sampler can share bytes without sharing clamp
             * state. Alternate it with the original across a fence. */
            for(unsigned pass=0;pass<2;pass++){
                initial=hal_xr_nv2a_stats();
                test_epoch++;
                hooks->on_draw(&d);
                g.tex.addr_u=1;hooks->on_draw(&d);g.tex.addr_u=3;
                hooks->on_flip(16,2560);
                CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
                s=hal_xr_nv2a_stats();
                CHECK(s.texture_uploads==initial.texture_uploads+(pass?0:1));
                CHECK(s.texture_hits==initial.texture_hits+(pass?2:1));
            }
            /* RGB565 Morton levels retain packed input for exact reuse. */
            g.tex.color=5;tex_regs[1]=0x04420529;
            for(unsigned j=0;j<3;j++){
                if(j==2)guest[BC_BASE+537]^=0x31;
                test_epoch++;hooks->on_draw(&d);hooks->on_flip(16,2560);
                CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
                CHECK(bc_reads==(j<2?5u:6u));
            }
            map_bc=false;
            test_epoch=0;g.tex=saved;tex_regs[1]=tex_regs[3]=0;
        }
        /* First geometry batch after clear-only swaps. Switch from BC3
         * to the white fallback without rebinding the shared vertex arena. */
        {
            struct nv2a_pb_gpu saved=g;
            HalXrNvStats initial=hal_xr_nv2a_stats();
            VertexAttr attr[16]={0};uint16_t ids[42];
            attr[0]=(VertexAttr){0x270000,2,4,16};attr[9]=(VertexAttr){0x271000,2,2,8};
            for(unsigned i=0;i<42;i++){
                ids[i]=i;
                for(unsigned j=0;j<4;j++)putf(0x270000+i*16+j*4,xyz[i%3][j]);
                putf(0x271000+i*8,i%3==1);putf(0x271004+i*8,i%3==2);
            }
            struct nv2a_pb_draw first={.prim=NV_PRIM_TRIANGLES,.attr=attr,.idx=ids,.idx_count=42};
            g.tex=(Texture){.offset=0x260000,.width=256,.height=256,.color=0x0f,
                            .valid=1,.addr_u=3,.addr_v=3,.filter=0x02022000};
            memset(guest+0x260000,0xff,65536);
            tex_regs[1]=0x08810f29;tex_regs[3]=0x4003ffc0;
            g.blend_enable=1;g.blend_sfactor=0x302;g.blend_dfactor=0x303;g.blend_equation=0x8006;
            hooks->on_draw(&first);
            uint32_t ctl=v.rc_ctl,final0=v.rc_fcw0,final1=v.rc_fcw1;
            g.tex.valid=0;v.rc_ctl=0;v.rc_fcw0=0x04200000;v.rc_fcw1=0x00001400;
            first.idx_count=12;hooks->on_draw(&first);
            first.prim=NV_PRIM_TRIANGLE_STRIP;first.idx_count=34;hooks->on_draw(&first);
            v.rc_ctl=ctl;v.rc_fcw0=final0;v.rc_fcw1=final1;
            hooks->on_flip(16,2560);
            hal_gx2_expand_bc_uploads(true);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            hal_gx2_expand_bc_uploads(false);
            s=hal_xr_nv2a_stats();
            CHECK(s.draws_presented==initial.draws_presented+3&&!s.render_errors&&!s.rejected);
            CHECK(s.arena_draws==initial.arena_draws+3&&s.attrib_binds==initial.attrib_binds+1);
            CHECK(s.texture_uploads==initial.texture_uploads+1);
            CHECK(draw_starts==3&&draw_completions==3&&state_fences==1);
            CHECK(hal_gx2_healthy()&&!hal_gx2_fault_code());
            g=saved;tex_regs[1]=tex_regs[3]=0;
        }
        /* Packed video. Compare a padded, odd-width line to the scalar
         * Kelvin decoder for both byte orders, then present both paths. */
        {
            Texture saved=g.tex;
            const uint8_t line[]={16,128,235,128,81,90,145,240,17,255,230,0};
            HalXrNvStats initial=hal_xr_nv2a_stats();
            for(unsigned order=0;order<2;order++){
                uint8_t packed[12],rgba[21];
                for(unsigned j=0;j<12;j++)packed[j]=line[j^order];
                rgba[20]=0x71;
                hal_kelvin_yuv422_row(rgba,packed,5,order!=0);
                for(unsigned j=0;j<5;j++){
                    uint32_t argb=0;
                    CHECK(nv2a_tex_decode_texel(0x24+order,packed,j,NULL,0,&argb)&&
                          rgba[4*j]==((argb>>16)&255)&&rgba[4*j+1]==((argb>>8)&255)&&
                          rgba[4*j+2]==(argb&255)&&rgba[4*j+3]==255);
                }
                CHECK(rgba[20]==0x71);
                unsigned offset=order?BC_BASE:0x74000;
                memcpy(guest+offset,packed,12);memcpy(guest+offset+16,packed,12);
                g.tex=(Texture){.offset=offset,.width=5,.height=2,.color=0x24+order,
                                .pitch=16,.addr_u=3,.addr_v=3,.valid=1};
                hooks->on_draw(&d);
            }
            hooks->on_flip(16,2560);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            s=hal_xr_nv2a_stats();
            CHECK(s.yuv_draws_presented==initial.yuv_draws_presented+2&&!s.rejected&&!s.render_errors);
            /* CPU writes between flips must invalidate a packed GX2 key,
             * even if the same guest address is reused for another frame. */
            g.tex=(Texture){.offset=0x60000,.width=640,.height=352,.color=0x12,
                            .pitch=2560,.addr_u=3,.addr_v=3,.valid=1};
            initial=s;
            for(unsigned pass=0;pass<3;pass++){
                if(pass==2)guest[0x60000+173*2560+117]^=0xa5;
                hooks->on_draw(&d);hooks->on_flip(16,2560);
                CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            }
            s=hal_xr_nv2a_stats();
            CHECK(s.texture_uploads==initial.texture_uploads+2&&s.texture_hits==initial.texture_hits+1);
            CHECK(s.texture_refreshes==initial.texture_refreshes+1&&!s.render_errors);
            g.tex=saved;
        }
        /* Multiple producer flips before the owner drains: preserve FIFO occupancy. */
        unsigned before=s.frames;HalXrNvStats base_stats=s;
        for(unsigned i=0;i<8;i++){hooks->on_draw(&d);hooks->on_flip(16,2560);}
        s=hal_xr_nv2a_stats();CHECK(s.frames==before+8&&s.queue_depth==8&&s.queue_peak>=8&&!s.dropped);
        for(unsigned i=0;i<8;i++)CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        s=hal_xr_nv2a_stats();CHECK(!s.queue_depth&&!s.queue_overflow);
        CHECK(s.texture_uploads==base_stats.texture_uploads+1&&s.texture_hits==base_stats.texture_hits+7);
        guest[128]^=0x80;
        hooks->on_draw(&d);hooks->on_flip(16,2560);
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        CHECK(hal_xr_nv2a_stats().texture_uploads==s.texture_uploads+1);
        guest[128]^=0x80;
        for(unsigned j=0;j<3;j++){
            g.tex.offset=256+j*64;
            hooks->on_draw(&d);
        }
        g.tex.offset=128;hooks->on_flip(16,2560);
        CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
        /* Q varies across the triangle. Preserve it for the fragment
         * stage instead of treating pre-multiplied ST as ordinary UVs. */
        {
            struct nv2a_pb_vsh prior=v;
            struct nv2a_pb_gpu prior_gpu=g;
            VertexAttr prior_tex=attrs[9];
            HalXrNvStats old=hal_xr_nv2a_stats();
            v=(struct nv2a_pb_vsh){0};v.rc_set=v.shader_set=1;
            v.shader_prog=1;v.rc_ctl=0x11101;v.rc_fcw0=0xc00;v.rc_fcw1=0x80;
            v.rc_cicw[0]=0xc8200000;v.rc_aicw[0]=0xd8301010;
            v.rc_cocw[0]=v.rc_aocw[0]=0xc0;
            g.format=0x128;g.pitch=2560;
            g.tex=(Texture){.offset=0x7000,.width=2,.height=2,.color=5,
                             .addr_u=3,.addr_v=3,.valid=1,.pitch=4};
            for(unsigned k=0;k<4;k++){guest[0x7000+2*k]=0;guest[0x7001+2*k]=248;}
            attrs[9]=(VertexAttr){0x7100,2,4,16};
            for(unsigned k=0;k<3;k++){
                float q=1u<<k;
                putf(0x7100+16*k,k==1?q:0);putf(0x7104+16*k,k==2?q:0);
                putf(0x710c+16*k,q);
            }
            hooks->on_draw(&d);hooks->on_flip(16,2560);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            s=hal_xr_nv2a_stats();
            CHECK(s.projected_draws==old.projected_draws+1&&!s.render_errors&&!s.rejected);
            attrs[9]=prior_tex;v=prior;g=prior_gpu;
        }
        /* Real GX2 offscreen clear/draw then borrowed texture in the same
         * frame. Use synthetic guest ranges, not title resources. */
        const Texture saved_tex=g.tex;const struct nv2a_pb_vsh saved_v=v;
        const uint32_t saved_format=g.format,saved_pitch=g.pitch;
        for(unsigned pass=0;pass<3;pass++){
            unsigned w=pass?320:128,h=pass?240:128,base=pass==2?0x280000:pass?0x240000:0x200000,bpp=pass==2?2:4;
            HalXrNvStats old=hal_xr_nv2a_stats();
            g.color_offset=base;g.pitch=w*bpp;g.format=pass==2?0x113:0x128;g.clip_w=w;g.clip_h=h;
            g.clear_color=pass==2?0xf800:pass?0xff00ff00:0xffff0000;g.tex.valid=0;v.rc_set=0;
            hooks->on_clear(pass==2?0x70:0xf0);hooks->on_zclear(1);hooks->on_draw(&d);
            g.color_offset=16;g.format=0x128;g.pitch=2560;g.clip_w=640;g.clip_h=480;
            g.tex=(Texture){.offset=base,.width=w,.height=h,.pitch=w*bpp,.color=pass==2?0x11:0x12,.addr_u=3,.addr_v=3,.valid=1};
            hooks->on_draw(&d);hooks->on_flip(16,2560);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            s=hal_xr_nv2a_stats();
            CHECK(s.offscreen_passes==old.offscreen_passes+3&&s.offscreen_samples==old.offscreen_samples+1);
            CHECK(s.draws_presented==old.draws_presented+1&&!s.render_errors&&!s.rejected);
        }
        /* A frame can seed two cube maps and a primary target. Cycle
         * through 13 partial surfaces twice and mutate one guest texel. */
        {
            HalXrNvStats initial=hal_xr_nv2a_stats();
            for(unsigned step=0;step<27;step++){
                unsigned base=0x210000+(step%13)*0x1000;
                if(step==26)guest[base+71]^=1;
                g.color_offset=base;g.pitch=128;g.format=0x05050228;
                g.clip_w=g.clip_h=32;g.tex.valid=0;v.rc_set=0;
                hooks->on_draw(&d);
                g.color_offset=16;g.format=0x128;g.pitch=2560;g.clip_w=640;g.clip_h=480;
                g.tex=(Texture){.offset=base,.width=32,.height=32,.pitch=128,
                     .color=6,.addr_u=3,.addr_v=3,.valid=1};
                hooks->on_draw(&d);hooks->on_flip(16,2560);
                CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            }
            s=hal_xr_nv2a_stats();
            CHECK(s.seed_hits==initial.seed_hits+13);
            CHECK(s.seed_misses==initial.seed_misses+14);
        }
        /* A full-size scene and two distinct scanout addresses. A depth-only
         * clear must not erase color. Submit multiple flips before draining
         * them, then change a single byte in the producer's last snapshot. */
        {
            HalXrNvStats before=hal_xr_nv2a_stats();
            native_hd=true;
            const unsigned scene=0x280000,scan[2]={0x10000,0x140000};
            g.format=0x128;g.pitch=2560;g.clip_w=640;g.clip_h=480;
            v.rc_set=0;
            for(unsigned i=0;i<4;i++){
                g.color_offset=scene;g.tex.valid=0;
                if(!i){g.clear_color=0xff3479b2;hooks->on_clear(0xf0);}
                if(i==3)guest[scene+2560*470+87]^=0x20;
                hooks->on_zclear(1);hooks->on_draw(&d);
                if(!i){
                    /* Two shared world draws behind the origin. Preserve
                     * the next three flips without a rear pose. */
                    float scene_rows[4][4]={{1,0,0,0},{0,1,0,0},{0,0,1,0},{0,0,1,0}};
                    float scale[4]={320,-240,1,0},offset[4]={320,240,0,0};
                    v.depth_enable=0;
                    hal_xr_material_draw(&d,scene_rows,scale,offset,false,false);
                    v.depth_enable=1;
                    for(unsigned j=0;j<3;j++){
                        putf(16*j,(float)(j==1?1:-1));
                        putf(16*j+4,(float)(j==2?2:1));
                        putf(16*j+8,-8.f);
                    }
                    for(unsigned j=0;j<2;j++)
                        hal_xr_material_draw(&d,scene_rows,scale,offset,false,false);
                    for(unsigned j=0;j<3;j++)for(unsigned k=0;k<4;k++)putf(16*j+4*k,xyz[j][k]);
                    v.depth_enable=0;
                }
                if(i>=2){
                    v.depth_enable=1;g.clip_y=i==2?0:16;g.clip_h=i==2?240:224;
                    hooks->on_draw(&d);g.clip_y=240;hooks->on_draw(&d);
                    g.clip_y=0;g.clip_h=480;v.depth_enable=0;
                }
                rear_test=i<2;
                repeat_test=i==1;
                g.color_offset=scan[i%2];
                if(i<2){g.clear_color=i?0xff003077:0xffaa3300;hooks->on_clear(0xf0);}
                g.tex=(Texture){.offset=scene,.width=640,.height=480,.pitch=2560,
                    .color=0x12,.addr_u=3,.addr_v=3,.valid=1};
                hooks->on_draw(&d);hooks->on_flip(g.color_offset,2560);
            }
            for(unsigned i=0;i<4;i++){
                HalFramePlan plan=hal_display_plan(&state);
                if(i>=2)plan.player2=HAL_PAD_KPAD;
                CHECK(hal_xr_nv2a_present(plan,NULL,NULL,NULL));
            }
            CHECK(hal_view_v(0,false,1)==0 && hal_view_v(1,false,1)==.5f);
            CHECK(hal_view_v(0,false,2)==.5f && hal_view_v(1,false,2)==1);
            CHECK(fabsf(hal_view_v(0,true,1)*720-24)<.001f);
            CHECK(split_views==1);
            s=hal_xr_nv2a_stats();
            CHECK(s.hd_scene==before.hd_scene+4);
            CHECK(rear_presented==1&&rear_holds==1&&hal_rear_target());
            /* The scene and resolve counters advance only after checking
             * both attachments are 1280x720. WHB can scan out at 1080p. */
            const GX2Surface *tv_out=&WHBGfxGetTVColourBuffer()->surface;
            CHECK(tv_out->width>=1280&&9*tv_out->width==16*tv_out->height);
            if(probe_count<10)snprintf(probes[probe_count++],144,
                "dual tv=%ux%u scene=1280x720 drc=854x480 rear=%u",
                tv_out->width,tv_out->height,rear_presented);
            CHECK(s.hd_display==before.hd_display+4);
            CHECK(s.rt_reused==before.rt_reused+5);
            CHECK(s.rt_preserved==before.rt_preserved+4&&s.rt_reseeds==before.rt_reseeds+1);
            CHECK(s.offscreen_samples==before.offscreen_samples+4);
            CHECK(!s.render_errors&&!s.dropped&&!s.rejected);
            /* Read the other scanout without writing it first. Then
             * invalidate its guest marker and require a normal upload. */
            g.color_offset=scan[0];g.tex.offset=scan[1];
            for(unsigned i=0;i<2;i++){
                if(i)guest[scan[1]+173]^=1;
                hooks->on_draw(&d);hooks->on_flip(scan[0],2560);
                CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
                CHECK(hal_xr_nv2a_stats().rt_feedback==s.rt_feedback+1);
            }
            CHECK(hal_xr_nv2a_stats().texture_uploads==s.texture_uploads+1);
            native_hd=false;
            g.color_offset=16;
        }
        /* Six Morton render targets sampled by a cubemap combiner. First
         * initialize all faces, then touch only +X depth. A CPU write to
         * the last byte of -Z must invalidate just that face. */
        {
            /* Check compiled GFD sampler metadata, not just GLSL text. */
            const unsigned cube_programs[]={11,13,23};
            for(unsigned i=0;i<3;i++){
                WHBGfxShaderGroup ps={0};
                bool loaded_cube=hal_xr_four_shader_load(&ps,cube_programs[i]);
                CHECK(loaded_cube);
                if(loaded_cube){
                    unsigned mask=0;
                    for(unsigned j=0;j<ps.pixelShader->samplerVarCount;j++){
                        const GX2SamplerVar *sampler=&ps.pixelShader->samplerVars[j];
                        if(sampler->name&&sampler->name[0]=='t'&&sampler->name[1]>='1'&&
                           sampler->name[1]<='6'&&!sampler->name[2]){
                            unsigned face=sampler->name[1]-'1';
                            if(sampler->location==HAL_GX2_FACE_FIRST+face)mask|=1u<<face;
                        }
                    }
                    CHECK(mask==0x3f);
                    hal_xr_shader_free(&ps);
                }
            }
            GX2Sampler face={0},edge={0};
            hal_kelvin_face_sampler(&face);
            GX2InitSampler(&edge,GX2_TEX_CLAMP_MODE_CLAMP,GX2_TEX_XY_FILTER_MODE_LINEAR);
            GX2InitSamplerZMFilter(&edge,GX2_TEX_Z_FILTER_MODE_NONE,GX2_TEX_MIP_FILTER_MODE_NONE);
            GX2InitSamplerLOD(&edge,0,0,0);
            CHECK(!memcmp(&face,&edge,sizeof face));
            const unsigned base=0x320000;
            const uint32_t colors[6]={0xffff0000,0xff00ff00,0xff0000ff,0xffffff00,0xff00ffff,0xffff00ff};
            uint32_t *reg=tex_regs+16;
            /* Ask for WRAP/BORDER and a mip filter. Face views override them. */
            reg[0]=base;reg[1]=0x0551062d;reg[2]=0x10401;reg[3]=0x4003ffc0;reg[5]=0x02062000;
            VertexAttr ca[16]={0};
            ca[0]=attrs[0];ca[9]=attrs[9];
            ca[10]=(VertexAttr){0x7300,2,2,12};ca[11]=(VertexAttr){0x7308,2,2,12};
            struct nv2a_pb_draw draw=d;draw.attr=ca;
            const float directions[3][3]={{1,1,1},{-1,-1,-1},{0,0,0}};
            for(unsigned i=0;i<3;i++)for(unsigned k=0;k<3;k++)putf(0x7300+i*12+k*4,directions[i][k]);
            for(unsigned pass=0;pass<3;pass++){
                if(pass==1){
                    /* No cube consumer on this flip. Repaint only -Z.
                     * The next draw must still find its GPU color. */
                    HalXrNvStats prior=hal_xr_nv2a_stats();
                    g.format=0x05050228;g.pitch=128;g.clip_w=g.clip_h=32;
                    g.color_offset=base+5*4096;g.tex.valid=0;v=(struct nv2a_pb_vsh){0};
                    g.clear_color=0xff804020;hooks->on_clear(0xf0);
                    g.color_offset=16;g.pitch=2560;g.format=0x128;g.clip_w=640;g.clip_h=480;
                    hooks->on_draw(&d);hooks->on_flip(16,2560);
                    CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
                    s=hal_xr_nv2a_stats();
                    CHECK(s.cube_deferred==prior.cube_deferred+1&&s.cube_groups==prior.cube_groups);
                    CHECK(s.offscreen_passes==prior.offscreen_passes+1);
                }
                HalXrNvStats before=hal_xr_nv2a_stats();
                g.format=0x05050228;g.pitch=128;g.clip_w=g.clip_h=32;
                g.color_offset=base;g.tex.valid=0;v=(struct nv2a_pb_vsh){0};
                if(!pass)for(unsigned i=0;i<6;i++){
                    g.color_offset=base+4096*i;g.clear_color=colors[i];hooks->on_clear(0xf0);
                }
                if(pass==1)hooks->on_zclear(1);
                if(pass==2)guest[base+6*4096-1]^=0x80;
                g.color_offset=16;g.pitch=2560;g.format=0x128;g.clip_w=640;g.clip_h=480;
                g.tex=(Texture){.offset=128,.width=1,.height=1,.pitch=4,.color=0x12,.valid=1,.addr_u=3,.addr_v=3};
                v.rc_set=v.shader_set=1;v.shader_prog=0x61;v.rc_ctl=0x11103;
                v.rc_fcw0=12;v.rc_fcw1=0x1c80;v.rc_f0[0]=0xffffffff;
                v.rc_cicw[0]=0xc9d10000;v.rc_aicw[0]=0xd9d11010;
                v.rc_cocw[0]=v.rc_aocw[0]=0xd0;
                v.rc_cicw[1]=0xc8c40000;v.rc_aicw[1]=0xd8301010;
                v.rc_cocw[1]=0x100c0;v.rc_aocw[1]=0xc0;
                v.rc_cicw[2]=0x14cdcc34;v.rc_cocw[2]=0xc00;
                hooks->on_draw(&draw);
                if(!pass){
                    /* Same descriptors, same addresses. Write new colors to
                     * all faces in reverse order, then sample twice. */
                    g.format=0x05050228;g.pitch=128;g.clip_w=g.clip_h=32;
                    for(unsigned j=6;j--;){
                        g.color_offset=base+4096*j;g.clear_color=colors[(j+1)%6];
                        hooks->on_clear(0xf0);
                    }
                    g.color_offset=16;g.pitch=2560;g.format=0x128;g.clip_w=640;g.clip_h=480;
                    hooks->on_draw(&draw);
                    /* A new T0 image must not invalidate the reflection bank. */
                    g.tex.offset=0xa1f0;
                    guest[g.tex.offset]=0x77;
                    hooks->on_draw(&draw);
                    g.tex.offset=128;
                    hooks->on_draw(&draw);
                }
                hooks->on_flip(16,2560);
                CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
                s=hal_xr_nv2a_stats();
                CHECK(!s.rejected&&!s.dropped&&!s.render_errors&&s.draws_presented==before.draws_presented+(pass?1:4));
                CHECK(s.cube_groups==before.cube_groups+(pass?1:4));
                CHECK(s.cube_hits==before.cube_hits+(pass?0:2));
                CHECK(s.cube_rebinds==before.cube_rebinds+(pass?1:2));
                CHECK(s.offscreen_samples==before.offscreen_samples+(pass==0?24:pass==1?1:0));
                CHECK(s.rt_feedback==before.rt_feedback+(pass?5:0));
                if(pass==1)CHECK(s.rt_preserved>=before.rt_preserved+1);
                if(pass==2)CHECK(s.texture_uploads==before.texture_uploads+1);
            }
            memset(tex_regs,0,sizeof tex_regs);
        }
        /* Captured combiner program, synthetic textures & four independent UVs.
         * The adapter receives ordered quad triangulation as six indices. */
        {
            HalXrNvStats old=hal_xr_nv2a_stats();
            const unsigned base=0x2c0000;
            uint32_t words[52]={0};float xy[4][2]={{0,0},{320,0},{320,240},{0,240}};
            VertexAttr av[16]={0};av[0]=(VertexAttr){0,2,4,52};av[3]=(VertexAttr){16,0,4,52};
            for(unsigned t=0;t<4;t++)av[9+t]=(VertexAttr){20+8*t,2,2,52};
            for(unsigned i=0;i<4;i++){
                float pos[4]={xy[i][0],xy[i][1],0,1};
                memcpy(words+i*13,pos,sizeof pos);words[i*13+4]=0xffffffff;
                for(unsigned t=0;t<4;t++){float uv[2]={(float)((i==1||i==2)?2-t*.25:0),(float)((i>=2)?2:0)};memcpy(words+i*13+5+2*t,uv,8);}
            }
            uint16_t quad[]={0,1,2,0,2,3};
            struct nv2a_pb_draw four={.prim=NV_PRIM_TRIANGLES,.attr=av,.idx=quad,.idx_count=6,.inline_data=1,.inline_buf=words,.inline_bytes=sizeof words};
            g.color_offset=base;g.pitch=0x280;g.format=0x113;g.clip_w=320;g.clip_h=240;g.clear_color=0xf800;
            g.tex.valid=0;v=(struct nv2a_pb_vsh){0};hooks->on_clear(0x70);
            for(unsigned t=0;t<4;t++){
                unsigned off=0x10000+t*64;uint32_t *r=tex_regs+16*t;
                r[0]=off;r[1]=0x11229;r[2]=0x10303;r[3]=0x4003ffc0;r[4]=8<<16;r[5]=0x02042000;r[7]=(2<<16)|2;
                memset(guest+off,0x20+0x20*t,16);
            }
            g.tex=(Texture){.offset=0x10000,.width=2,.height=2,.pitch=8,.color=0x12,.valid=1,.addr_u=3,.addr_v=3,.filter=0x02042000};
            v.rc_set=v.shader_set=1;v.shader_prog=0x8421;v.rc_ctl=0x11102;
            v.rc_cicw[0]=0x11c8c931;v.rc_aicw[0]=0x11d8d931;
            v.rc_cicw[1]=0x11ccca31;v.rc_aicw[1]=0x11dcda31;
            for(unsigned i=0;i<2;i++)v.rc_cocw[i]=v.rc_aocw[i]=0xc00;
            v.rc_f0[0]=0x7f003f7f;v.rc_f0[1]=0xa8003f7f;
            v.rc_fcw0=0x110c0b00;v.rc_fcw1=0x1c80;v.rc_sf[0]=0xbf003f7f;
            Nv2aCombiner reference={.control=v.rc_ctl,.final0=v.rc_fcw0,.final1=v.rc_fcw1,.final_c0=v.rc_sf[0]};
            memcpy(reference.color_icw,v.rc_cicw,sizeof reference.color_icw);
            memcpy(reference.alpha_icw,v.rc_aicw,sizeof reference.alpha_icw);
            memcpy(reference.color_ocw,v.rc_cocw,sizeof reference.color_ocw);
            memcpy(reference.alpha_ocw,v.rc_aocw,sizeof reference.alpha_ocw);
            memcpy(reference.factor0,v.rc_f0,sizeof reference.factor0);
            float test_tex[4][4]={{1,0,0,1},{0,1,0,1},{0,0,1,1},{1,1,1,1}},actual[4];
            nv2a_rc_eval(&reference,col,zero,zero,test_tex,actual);
            float a0=127.f/255,a1=168.f/255,af=191.f/255;
            CHECK(fabsf(actual[0]-(af*a1*a0+1-af))<.0001f);
            CHECK(fabsf(actual[1]-(af*a1*(1-a0)+1-af))<.0001f);
            CHECK(fabsf(actual[2]-(af*(1-a1)+1-af))<.0001f&&fabsf(actual[3]-1)<.0001f);

            /* Repeat the same block, change its second factor and clip,
             * then return to the full target before it is sampled. */
            uint32_t keep=g.color_keep;
            hooks->on_draw(&four);hooks->on_draw(&four);
            g.clip_x=2;g.clip_w=316;g.color_keep=0xff000000;
            v.rc_f0[1]^=0x00010000;hooks->on_draw(&four);
            g.clip_x=0;g.clip_w=320;g.color_keep=keep;
            v.rc_f0[1]^=0x00010000;hooks->on_draw(&four);
            g.color_offset=16;g.pitch=2560;g.format=0x128;g.clip_w=640;g.clip_h=480;
            v=(struct nv2a_pb_vsh){0};g.tex=(Texture){.offset=base,.width=320,.height=240,.pitch=640,.color=0x11,.addr_u=3,.addr_v=3,.valid=1};
            memset(tex_regs,0,sizeof tex_regs);hooks->on_draw(&d);hooks->on_flip(16,2560);
            CHECK(hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL));
            s=hal_xr_nv2a_stats();CHECK(s.offscreen_passes==old.offscreen_passes+5&&s.offscreen_samples==old.offscreen_samples+1);
            CHECK(s.draws_presented==old.draws_presented+1&&!s.render_errors&&!s.rejected);
        }
        g.tex=saved_tex;v=saved_v;g.format=saved_format;g.pitch=saved_pitch;
        /* Stress real indexed draws, depth/color clears, resource reuse and
         * both display contexts for at least six seconds. */
        CHECK(OSGetCoreId()==1);
        unsigned rejected_before=hal_gx2_rejected_calls();
        bool created=OSCreateThread(&other,nonowner,0,NULL,other_stack+sizeof other_stack,
                                    sizeof other_stack,16,OS_THREAD_ATTRIB_AFFINITY_CPU2)!=0;
        CHECK(created);if(created){int result=-1;OSResumeThread(&other);CHECK(OSJoinThread(&other,&result)&&result==0);}
        CHECK(hal_gx2_rejected_calls()==rejected_before+2);
        unsigned start_frames=hal_gx2_frames();OSTime start=OSGetSystemTime();
        while(OSGetSystemTime()-start<OSSecondsToTicks(6)){
            if(!WHBProcIsRunning()){CHECK(false && "ProcUI stop");break;}
            hooks->on_clear(0xf0);hooks->on_zclear(1);hooks->on_draw(&d);hooks->on_flip(16,2560);
            if(!hal_xr_nv2a_present(hal_display_plan(&state),NULL,NULL,NULL)){CHECK(false);break;}
            stress_frames++;
        }
        stress_ms=OSTicksToMilliseconds(OSGetSystemTime()-start);
        CHECK(quad_coverage==1);
        CHECK(quad_position==1);
        CHECK(native_probes==1);
        CHECK(quad_probes==1&&quad_controls==1&&quad_variants==1);
        CHECK(stress_ms>=6000);CHECK(stress_frames>=100);CHECK(hal_gx2_frames()-start_frames==stress_frames);
        s=hal_xr_nv2a_stats();CHECK(!s.rejected&&!s.render_errors&&!s.dropped);
        /* A CPU byte write into a GPU-produced surface is a mixed hazard:
         * strict failure, not a stale RAM snapshot or fake GPU output. */
        g.color_offset=0x200000;g.pitch=512;g.format=0x128;g.clip_w=g.clip_h=128;
        g.tex.valid=0;v.rc_set=0;hooks->on_clear(0xf0);
        guest[0x200011]^=0x80;
        g.color_offset=16;g.pitch=2560;g.clip_w=640;g.clip_h=480;
        g.tex=(Texture){.offset=0x200000,.width=128,.height=128,.pitch=512,.color=0x12,.addr_u=3,.addr_v=3,.valid=1};
        hooks->on_draw(&d);hooks->on_flip(16,2560);
        s=hal_xr_nv2a_stats();CHECK(s.rejected==1&&s.dropped==1&&s.texture_fail_reason==5);
        d.program=1;hooks->on_draw(&d);hooks->on_flip(16,2560);s=hal_xr_nv2a_stats();CHECK(s.rejected==2&&s.dropped==2);
        CHECK(probe_count==10);
        hal_xr_nv2a_unregister();CHECK(!hooks);
        CHECK(!scene_words(shader.vertexShader));
        /* Tear down the adapter with queued work, just as at a level exit. */
        for(unsigned repeat=0;repeat<12;repeat++){
            cfg.probe_frames=false;
            bool ok=hal_xr_nv2a_register(&cfg);
            CHECK(ok&&hooks);
            if(!ok||!hooks)break;
            g.tex.valid=0;g.color_offset=16;g.format=0x128;g.pitch=2560;
            g.clip_w=640;g.clip_h=480;g.clip_y=g.clip_x=0;d.program=0;
            hooks->on_clear(0xf0);hooks->on_flip(16,2560);
            CHECK(hal_xr_nv2a_stats().queue_depth==1);
            hal_xr_nv2a_unregister();
            CHECK(!hooks&&!scene_words(shader.vertexShader));
        }
        hal_xr_shader_free(&shader);
    }
    hal_xr_audio_prepare();CHECK(xa2_channels()==2);CHECK(xa2_init());
    if(xa2_is_active()){
        /* Exercise both ring wrap and a burst larger than the old software
         * queue without driving the video loop or the manual AX pump. */
        enum { burst=2*HAL_AX_BUFFER_COUNT*HAL_AX_BUFFER_FRAMES+128 };
        CHECK(xa2_get_buffer_size()*xa2_get_buffer_count()==8192);
        static int16_t pcm[burst*2];
        for(unsigned i=0;i<burst;i++){pcm[i*2]=i%2?8:-8;pcm[i*2+1]=-pcm[i*2];}
        CHECK(xa2_submit_samples(pcm,burst));
        xa2_expect_drain();
        HalAudioAxStats stats={0};
        for(unsigned i=0;i<200&&stats.delivered<burst;i++){
            OSSleepTicks(OSMillisecondsToTicks(10));stats=hal_audio_ax_stats();
        }
        CHECK(stats.callbacks>0);
        CHECK(stats.delivered==burst&&stats.nonzero==burst);
        CHECK(xa2_samples_played()==burst&&xa2_queued_samples()==0);
        /* Short UI sounds still start immediately with an empty queue. */
        CHECK(xa2_submit_samples(pcm,32));xa2_expect_drain();
        for(unsigned i=0;i<50&&xa2_queued_samples();i++)OSSleepTicks(OSMillisecondsToTicks(10));
        CHECK(xa2_samples_played()==burst+32);
        xa2_shutdown();
    }
    CHECK(!xa2_is_active());HalMediaCallbacks cb={.next=next};hal_xr_audio_set_transport(&cb);HalMediaCallbacks media=hal_xr_audio_media_callbacks();
    HalDisplayState state=hal_display_init();HalTouchEvent t={.active=true,.pressed=true,.x=260,.y=430};hal_media_touch(hal_display_plan(&state),t,&media);CHECK(called==1);hal_display_mode(&state,HAL_TWO_PLAYER);hal_media_touch(hal_display_plan(&state),t,&media);CHECK(called==1);
    CHECK(swap_events==3);
    CHECK(expanded_chains==3);
    xr_mem2_release(&pressure);
    CHECK(!pressure.count);
    if(WHBMountSdCard()){char path[256];snprintf(path,sizeof path,"%s/xr_adapter_contract.txt",WHBGetSdCardMountPath());FILE *f=fopen(path,"w");if(f){fprintf(f,"mem2_held_mib=%u budget=%u constrained=%u\nrgba8_mip_chains=%u\n",held_mib,budget,constrained,expanded_chains);for(unsigned j=0;j<probe_count;j++)fprintf(f,"%s\n",probes[j]);fprintf(f,"checks=%u\nfail=%u\nshader_loaded=%d\nstress_frames=%u\nstress_ms=%llu\nowner_rejections=%u\n",checks,fail,loaded,stress_frames,(unsigned long long)stress_ms,hal_gx2_rejected_calls());fprintf(f,"gx2_frames=%u healthy=%d fault=%u\n%s",hal_gx2_frames(),hal_gx2_healthy(),hal_gx2_fault_code(),failures);if(gx){GX2ContextState *c=WHBGfxGetTVContextState();fprintf(f,"tv_ctx=%p size=%u first=%08x depth=%x\n",c,c->shadowDisplayListSize,c->shadowDisplayList[0],WHBGfxGetTVDepthBuffer()->surface.format);}fclose(f);}WHBUnmountSdCard();}
    if(gx)hal_gx2_shutdown();WHBProcShutdown();return fail?1:0;
}
