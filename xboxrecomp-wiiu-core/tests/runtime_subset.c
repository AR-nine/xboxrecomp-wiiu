#include "xr_imports.h"
#include "xr_yuv420.h"
#include "../ports/nv2a/nv2a_state.h"
#include "xr_pb_exec.h"
#include "nv2a_pb_state.h"
#include "xr_telemetry.h"
#include "xr_boot.h"
#include "xr_recomp_services.h"
#include "xr_apu_port.h"
#include "xr_device_sync.h"
#include "hal/xboxrecomp_adapter.h"
#include "apu_xaudio2.h"
#include <whb/proc.h>
#include <whb/sdcard.h>
#include <coreinit/event.h>
#include <coreinit/time.h>
#include <string.h>
extern uint64_t nv2a_mmio_read(NV2AState *,uint64_t,unsigned);
extern void nv2a_mmio_write(NV2AState *,uint64_t,uint64_t,unsigned);
static FILE *report;static unsigned checks,fail;
#define CHECK(x) do{checks++;if(!(x)){fail++;if(report)fprintf(report,"FAIL %d: %s\n",__LINE__,#x);}}while(0)
static unsigned methods;static uint32_t last_method,last_param;
static bool method(void *ctx,uint32_t sub,uint32_t m,uint32_t p){if(ctx!=&methods||sub!=2||m==0x100)return false;methods++;last_method=m;last_param=p;return true;}
static int samples;static int16_t left,right;
static int pcm(const int16_t *p,int n){samples+=n;left=p[0];right=p[1];return 1;}
static bool invoke(XrImports *r,unsigned ord,const uint32_t *a,unsigned n,uint32_t *result){
    XrImportFrame f={0,0x1000};for(unsigned i=0;i<n;i++)if(!xr_guest_store(r->memory,f.esp+4*i,4,a[i]))return false;
    if(!xr_import_dispatch(r,ord,&f)||f.esp!=0x1000+4*n)return false;*result=f.eax;return true;
}
typedef struct {XrNt *nt;uint32_t ids[2];OSEvent ready;XrNtStatus result;} WaitJob;
static int wait_job(void *arg){WaitJob *j=arg;int64_t timeout=-10000000;OSSignalEvent(&j->ready);j->result=xr_nt_wait_many(j->nt,j->ids,2,false,true,&timeout);return 0;}
typedef struct {NV2AState *gpu;OSEvent done;bool updated;} TickJob;
static int try_display_tick(void *arg){
    TickJob *job=arg;
    job->updated=xr_nv2a_try_tick(job->gpu);
    OSSignalEvent(&job->done);
    return 0;
}
typedef struct {XrDeviceCond cond;OSMutex mutex;OSEvent ready;bool result;} CondJob;
static int cond_job(void *arg){CondJob *j=arg;uint32_t ms=500;OSLockMutex(&j->mutex);OSSignalEvent(&j->ready);j->result=xr_device_cond_wait(&j->cond,&j->mutex,&ms);OSUnlockMutex(&j->mutex);return 0;}
/* Standalone synthetic setup stream, no title data or code. */
#include "xr_vsh_cache.h"
#include "xr_stream32.h"
#include <math.h>
#if __has_include("../../wiiu-hal/include/hal/kelvin_clip.h")
#include "../../wiiu-hal/include/hal/kelvin_clip.h"
#elif __has_include("../../wiiu-hal-lab/include/hal/kelvin_clip.h")
#include "../../wiiu-hal-lab/include/hal/kelvin_clip.h"
#else
#include "hal/kelvin_clip.h"
#endif
/* Synthetic Kelvin instruction builder. An operand carries its bank,
 * register and (optionally negated) lane selection. V and C indices
 * occupy shared fields across the three operands. */
typedef struct {unsigned bank,reg,swz;} TestOperand;
static void test_vsh_op(uint32_t w[4],unsigned mac,unsigned ilu,
                        TestOperand a,TestOperand b,TestOperand c,
                        unsigned reg,unsigned mask,unsigned imask,
                        unsigned output,unsigned omask,unsigned from_ilu){
    unsigned vi=a.bank==2?a.reg:b.bank==2?b.reg:c.bank==2?c.reg:0;
    unsigned ci=a.bank==3?a.reg:b.bank==3?b.reg:c.bank==3?c.reg:0;
    unsigned ra=a.bank==1?a.reg:0,rb=b.bank==1?b.reg:0,rc=c.bank==1?c.reg:0;
    w[0]=0;
    w[1]=(mac<<21)|(ilu<<25)|(ci<<13)|(vi<<9)|a.swz;
    w[2]=(ra<<28)|(a.bank<<26)|(b.swz<<17)|(rb<<13)|(b.bank<<11)|(c.swz<<2)|(rc>>2);
    w[3]=(rc<<30)|(c.bank<<28)|(mask<<24)|(reg<<20)|(imask<<16)|
         (omask<<12)|(1u<<11)|(output<<3)|(from_ilu<<2);
}
static void test_directional_vsh(void){
    static uint32_t code[NV2A_VSH_SLOTS][4];
    static float c[NV2A_VSH_CONSTANTS][4]={
        [23]={4,-3,8,1},[24]={0,.6f,.8f,0},[25]={1,0,0,12},[26]={.125f,.5f},
        [32]={1},[33]={0,1},[34]={0,0,1},[35]={0,0,0,1},
        [40]={0,0,25},[41]={320,-240,1,1},[42]={320,240,0,0}
    };
    enum {mov=1,mul=2,add=3,mad=4,dp3=5,dp4=7,minimum=9,rcc=3,rsq=4,lit=7};
    enum {xyzw=0x1b,xxxx=0,zzzz=0xaa,wwww=0xff,xyyy=0x15,neg=0x100};
#define TR(n,s) ((TestOperand){1,n,s})
#define TV(n,s) ((TestOperand){2,n,s})
#define TC(n,s) ((TestOperand){3,n,s})
    const TestOperand none={0};
    /* Build the view ray, pass RGB through, and compute the specular
     * contribution from the reflected light direction. */
    test_vsh_op(code[0],add,0,TV(0,xyzw),none,TC(23,neg|xyzw),2,14,0,0,0,0);
    test_vsh_op(code[1],dp3,0,TV(2,xyzw),TC(24,xyzw),none,5,1,0,0,0,0);
    test_vsh_op(code[2],dp3,mov,TR(2,xyzw),TR(2,xyzw),TV(3,xyzw),3,1,0,3,14,1);
    test_vsh_op(code[3],mov,0,TC(25,xyzw),none,none,9,9,0,0,0,0);
    test_vsh_op(code[4],mul,rsq,TV(2,xyzw),TR(5,wwww),TR(3,wwww),6,14,1,0,0,0);
    test_vsh_op(code[5],add,0,TV(9,xyyy),none,TC(26,xyyy),0,0,0,9,12,0);
    test_vsh_op(code[6],mul,0,TR(2,xyzw),TR(1,wwww),none,4,14,0,0,0,0);
    test_vsh_op(code[7],add,0,TR(6,xyzw),none,TR(6,xyzw),7,14,0,0,0,0);
    test_vsh_op(code[8],dp4,0,TV(0,xyzw),TC(32,xyzw),none,0,0,0,0,8,0);
    test_vsh_op(code[9],add,0,TR(7,xyzw),none,TC(24,neg|xyzw),8,14,0,0,0,0);
    test_vsh_op(code[10],dp4,0,TV(0,xyzw),TC(33,xyzw),none,0,0,0,0,4,0);
    test_vsh_op(code[11],dp3,0,TR(4,xyzw),TR(8,xyzw),none,9,4,0,0,0,0);
    test_vsh_op(code[12],dp4,0,TV(0,xyzw),TC(35,xyzw),none,0,0,0,0,1,0);
    test_vsh_op(code[13],dp4,lit,TV(0,xyzw),TC(34,xyzw),TR(9,xyzw),1,0,2,0,2,0);
    test_vsh_op(code[14],mul,0,TV(3,wwww),TR(1,zzzz),none,0,0,0,3,1,0);
    test_vsh_op(code[15],minimum,0,TR(12,zzzz),TC(40,zzzz),none,0,0,0,5,15,0);
    test_vsh_op(code[16],mul,rcc,TR(12,xyzw),TC(41,xyzw),TR(12,wwww),1,0,8,0,14,0);
    test_vsh_op(code[17],mad,0,TR(12,xyzw),TR(1,xxxx),TC(42,xyzw),0,0,0,0,14,0);
    code[17][3]|=1u;
    XrMatrixPlan matrix={0};
    const XrVshProgram *plan=xr_vsh_prepare(code,0);
    CHECK(plan&&xr_vsh_lower(plan,c,&matrix));
    CHECK(matrix.light==XR_LIGHT_DIRECTIONAL);
    CHECK(!memcmp(matrix.effects[7],c[23],sizeof c[23]));
    CHECK(!memcmp(matrix.effects[8],c[25],sizeof c[25]));
    CHECK(!memcmp(matrix.effects[3],c[24],sizeof c[24]));
    /* Compare the actual GX2 position attribute with the reference VSH
     * after its viewport instructions, including negative homogeneous W. */
    {
        float in[16][4]={{.25f,-.75f,2.f,1.f},[2]={0,1,0,1}};
        float rows[16],clip[4];
        c[32][1]=.3f;c[33][3]=.125f;c[34][2]=.25f;
        c[35][2]=.5f;c[41][2]=8388607.f;c[42][2]=8192.f;
        c[42][0]=317.f;c[42][1]=241.f;
        CHECK(xr_vsh_lower(plan,c,&matrix));
        hal_kelvin_clip_rows(rows,matrix.rows,matrix.scale,matrix.offset,640,480,16777215.f);
        for(unsigned i=0;i<2;i++){
            Nv2aVshOut ref;
            in[0][2]=i?-6.f:2.f;
            nv2a_vsh_run(code,0,c,0,in,&ref);
            float *p=ref.o[0],w=p[3];
            float expected[4]={(p[0]/320.f-1.f)*w,(1.f-p[1]/240.f)*w,p[2]*w/16777215.f,w};
            hal_kelvin_clip(clip,rows,in[0]);
            CHECK(ref.ok);
            for(unsigned j=0;j<4;j++)CHECK(fabsf(clip[j]-expected[j])<1e-5f);
        }
    }
    /* D0, including the LIT exponent and input alpha, must match
     * the interpreter even when position.w is one. */
    {
        float in[16][4]={{4,0,4,1},[2]={0,1,0,1},[3]={.35f,.25f,.1f,.75f}};
        Nv2aVshOut ref;
        float d0[4],t1[3];
        nv2a_vsh_run(code,0,c,0,in,&ref);
        xr_vsh_light(&matrix,in,d0,t1);
        CHECK(ref.ok&&d0[3]>.7f);
        for(unsigned j=0;j<4;j++)CHECK(fabsf(d0[j]-ref.o[NV2A_VSH_O_D0][j])<1e-5f);
        XrMatrixPlan cube={0};
        float (*k)[4]=cube.effects;
        CHECK(xr_vsh_cube_exact(0x61,true,false));
        CHECK(xr_vsh_cube_exact(0x61,false,true));
        CHECK(!xr_vsh_cube_exact(0x61,false,false));
        CHECK(!xr_vsh_cube_exact(0x21,true,true));
        cube.light=XR_LIGHT_CUBE;
        float rigid[16][4]={{2,3,4,1}, {0}, {-.25f,.5f,.75f,1}};
        uint32_t lanes[20];
        CHECK(xr_vsh_extended(&cube)&&xr_vsh_skin_pack(&cube,NULL,rigid,lanes));
        float expected[20]={2,3,4,.75f,0,0,1,0,0,0,0,1,0,0,-.25f,.5f,0,0,1,0};
        CHECK(!memcmp(lanes,expected,sizeof lanes));
        rigid[0][3]=0;CHECK(!xr_vsh_skin_pack(&cube,NULL,rigid,lanes));
        CHECK(!xr_vsh_stream_allowed(&cube,0x61));
        CHECK(!xr_vsh_stream_allowed(&cube,0x21));
        CHECK(!xr_vsh_stream_allowed(&matrix,0x61));
        CHECK(xr_vsh_stream_allowed(&matrix,0x21));
        CHECK(xr_vsh_stream_allowed(&matrix,1));
        k[0][0]=k[1][1]=k[2][2]=1.f;
        k[3][3]=.25f;k[6][3]=.5f;
        k[7][2]=4.f;k[8][0]=.125f;k[8][1]=.5f;k[8][2]=k[8][3]=1.f;
        in[0][0]=in[0][2]=0.f;
        for(int i=-1;i<=1;i++){
            in[2][0]=(float)i;in[2][1]=0.f;in[2][2]=i?0.f:1.f;
            xr_vsh_light(&cube,in,d0,t1);
            CHECK(d0[0]==.5f+.25f*i&&d0[1]==d0[0]&&d0[2]==d0[0]);
            CHECK(d0[3]==(i?.625f:.125f));
            CHECK(t1[2]==(i?-1.f:1.f));
        }
        /* Mixed rows and signs, non-unit W, translated eye and a degenerate
         * view ray. A changed low bit in T1 can select a different cube face. */
        for(unsigned i=0;i<8;i++){
            float rd[4],rt[3];
            for(unsigned a=0;a<3;a++)for(unsigned b=0;b<4;b++)
                k[a][b]=(float)((int)((a*7+b*3+i)%13)-6)*.125f;
            for(unsigned a=0;a<4;a++){
                in[0][a]=(float)((int)((3*a+i)%7)-3)*.25f;
                in[2][a]=(float)((int)((5*a+2*i)%9)-4)*.125f;
            }
            if(i==0){
                for(unsigned a=0;a<4;a++)in[0][a]=0.f;
                k[7][2]=0.f;
            }else k[7][2]=(float)i*.5f;
            xr_vsh_light_reference(&cube,in,rd,rt);
            xr_vsh_light(&cube,in,d0,t1);
            CHECK(!memcmp(d0,rd,sizeof rd)&&!memcmp(t1,rt,sizeof rt));
        }
    }
    /* Vary only the pre-viewport depth. The viewport maps Z to millions
     * of depth units and must have no influence on oFog or texture UV. */
    for(unsigned j=0;j<3;j++){
        float in[16][4]={{0,0,50.f*j,1},[2]={0,1,0,1},[9]={.125f,.25f}};
        Nv2aVshOut ref;
        nv2a_vsh_run(code,0,c,0,in,&ref);
        float f=xr_vsh_fog(&matrix,in[0],0x2601,2.f,-.04f);
        CHECK(ref.ok&&fabsf(f-(1.f-.5f*j))<1e-5f);
        CHECK(fabsf(f-(1.f-.04f*ref.o[NV2A_VSH_O_FOG][0]))<1e-5f);
        for(unsigned k=0;k<2;k++)CHECK(in[9][k]+matrix.uv_add[k]==ref.o[NV2A_VSH_O_T0][k]);
    }
    test_vsh_op(code[14],mov,0,TR(1,zzzz),none,none,0,0,0,3,1,0);
    CHECK(xr_vsh_lower(xr_vsh_prepare(code,0),c,&matrix)&&matrix.full_specular);
    /* The same shape with a different reflection source must fall back. */
    test_vsh_op(code[11],dp3,0,TR(4,xyzw),TR(7,xyzw),none,9,4,0,0,0,0);
    plan=xr_vsh_prepare(code,0);
    CHECK(plan&&!xr_vsh_lower(plan,c,&matrix));
    /* Position scaling before the deferred reciprocal. Exercise both
     * particle colors, including the parallel UV+RCC instruction. */
    for(unsigned i=0;i<4;i++)
        test_vsh_op(code[i],dp4,0,TV(0,xyzw),TC(32+i,xyzw),none,0,0,0,0,8>>i,0);
    test_vsh_op(code[4],mul,0,TR(12,26),TC(41,26),none,0,0,0,0,14,0);
    test_vsh_op(code[5],mov,rcc,TV(9,xyzw),none,TR(12,wwww),0,0,8,9,15,0);
    test_vsh_op(code[6],mad,0,TR(12,26),TR(1,xxxx),TC(42,26),0,0,0,0,14,0);
    code[6][3]|=1;
    CHECK(xr_vsh_lower(xr_vsh_prepare(code,0),c,&matrix)&&matrix.uv&&!matrix.color);
    memcpy(code[7],code[6],16);
    for(unsigned j=0;j<2;j++){
        if(j)test_vsh_op(code[6],add,0,TV(3,xyzw),none,TV(3,xyzw),0,0,0,3,15,0);
        else test_vsh_op(code[6],0,mov,none,none,TV(3,xyzw),0,0,0,3,15,1);
        CHECK(xr_vsh_lower(xr_vsh_prepare(code,0),c,&matrix)&&matrix.uv&&matrix.color&&matrix.twice==j);
        float v[16][4]={{.125f,-.5f,.25f,1},[3]={.375f,.25f,.125f,.5f},[9]={.5f,.75f,0,1}};
        Nv2aVshOut ref;nv2a_vsh_run(code,0,c,0,v,&ref);
        CHECK(ref.ok&&!memcmp(ref.o[9],v[9],16));
        for(unsigned k=0;k<4;k++)CHECK(ref.o[3][k]==v[3][k]*(1+j));
        /* The immediate path retains native V0 and V9 dwords plus the
         * exact SET_VERTEX_DATA4UB word (RGBA, least significant byte
         * first). Check all fetch bytes against the array path, and the
         * decoded result against the actual Kelvin instructions. */
        for(unsigned i=0;i<8;i++){
            uint32_t pos[4]={0x3e000000u+i,0xbf000000u,0x3e800000u,0x3f800000u};
            uint32_t uv[4]={0x3f000000u,0x3f400000u-i,0,0x3f800000u};
            uint32_t rgba=0x007f80ffu^(0x21130517u*i);
            uint32_t dst[8],array[8],xyz[3],st[2];
            uint8_t color[4];
            memcpy(v[0],pos,16);memcpy(v[9],uv,16);
            for(unsigned k=0;k<3;k++)xyz[k]=__builtin_bswap32(pos[k]);
            for(unsigned k=0;k<2;k++)st[k]=__builtin_bswap32(uv[k]);
            for(unsigned k=0;k<4;k++){
                unsigned channel=(rgba>>(k*8))&255;
                v[3][k]=channel/255.f;
                channel*=1+j;color[k]=channel>255?255:channel;
            }
            nv2a_vsh_run(code,0,c,0,v,&ref);
            CHECK(xr_stream32_particle(dst,pos,uv,rgba,0xab332211u,matrix.twice)&&
                  xr_stream32_pack(array,(uint8_t *)xyz,color,NULL,(uint8_t *)st,0xab332211u)&&
                  !memcmp(dst,array,32));
            CHECK(ref.ok&&!memcmp(ref.o[9],v[9],16));
            for(unsigned k=0;k<4;k++){
                float scalar=ref.o[3][k]<1.f?ref.o[3][k]:1.f;
                float fetched=((uint8_t *)dst)[16+k]/255.f;
                CHECK(!memcmp(&scalar,&fetched,4));
            }
            uv[3]=0;CHECK(!xr_stream32_particle(dst,pos,uv,rgba,0,false));
            uv[3]=0x3f800000;pos[3]=0xbf800000;CHECK(!xr_stream32_particle(dst,pos,uv,rgba,0,false));
            pos[3]=0x3f800000;pos[2]=0x7fc00000;CHECK(!xr_stream32_particle(dst,pos,uv,rgba,0,false));
        }
    }
    code[5][3]^=1u<<16;
    CHECK(!xr_vsh_lower(xr_vsh_prepare(code,0),c,&matrix));
    float fx[16][4]={{.25f,.5f,.75f,1},[2]={.25f,.5f,.75f,1},
                    [9]={.25f,.125f,0,1},[10]={.5f,.625f,0,1}};
    c[58][3]=.25f;c[59][0]=.25f;c[59][1]=.125f;c[59][2]=.5f;c[59][3]=.125f;
    uint32_t packed[20];float f[20];Nv2aVshOut ref;
    test_vsh_op(code[5],mov,rcc,TV(9,xyzw),none,TR(12,wwww),0,0,8,9,15,0);
    test_vsh_op(code[6],0,mov,none,none,TV(10,0x5b),0,0,0,10,7,1);
    memcpy(code[8],code[7],16);
    test_vsh_op(code[7],add,0,TV(10,xxxx),none,TC(58,wwww),0,0,0,10,8,0);
    CHECK(xr_vsh_lower(xr_vsh_prepare(code,0),c,&matrix)&&matrix.light==XR_LIGHT_SCROLL);
    CHECK(xr_vsh_effect_pack(&matrix,fx,NULL,packed));memcpy(f,packed,sizeof f);
    nv2a_vsh_run(code,0,c,0,fx,&ref);
    CHECK(ref.ok&&ref.o[10][0]==f[10]+matrix.effects[0][0]&&ref.o[10][1]==f[11]);
    test_vsh_op(code[4],mov,0,TC(59,xyzw),none,none,0,0,0,3,15,0);
    test_vsh_op(code[5],mul,rcc,TR(12,xyzw),TC(41,xyzw),TR(12,wwww),1,0,8,0,14,0);
    test_vsh_op(code[6],mad,0,TR(12,xyzw),TR(1,xxxx),TC(42,xyzw),0,0,0,0,14,0);
    code[6][3]|=1;
    CHECK(xr_vsh_lower(xr_vsh_prepare(code,0),c,&matrix)&&matrix.light==XR_LIGHT_CONSTANT);
    nv2a_vsh_run(code,0,c,0,fx,&ref);
    CHECK(ref.ok&&!memcmp(ref.o[3],matrix.effects[0],16));
    memcpy(code[9],code[5],16);memcpy(code[10],code[6],16);
    test_vsh_op(code[4],mov,0,TV(9,xyzw),none,none,0,0,0,9,15,0);
    test_vsh_op(code[5],dp3,0,TV(2,xyzw),TC(59,xyzw),none,2,15,0,0,0,0);
    test_vsh_op(code[6],minimum,0,TR(12,zzzz),TC(40,zzzz),none,0,0,0,5,15,0);
    test_vsh_op(code[7],mul,0,TR(2,xyzw),TC(59,xyzw),none,3,15,0,0,0,0);
    test_vsh_op(code[8],add,0,TR(3,xyzw),none,TC(58,xyzw),0,0,0,3,15,0);
    CHECK(xr_vsh_lower(xr_vsh_prepare(code,0),c,&matrix)&&matrix.light==XR_LIGHT_DIFFUSE);
    CHECK(xr_vsh_effect_pack(&matrix,fx,c[59],packed));memcpy(f,packed,sizeof f);
    nv2a_vsh_run(code,0,c,0,fx,&ref);
    CHECK(ref.ok&&!memcmp(f+12,c[59],12)&&!memcmp(f+4,ref.o[9],8));
    const float *d=matrix.effects[0];
    float dot=f[6]*d[0]+f[7]*d[1]+f[8]*d[2];
    for(unsigned k=0;k<4;k++)CHECK(ref.o[3][k]==dot*matrix.effects[1][k]+matrix.effects[2][k]);
    code[8][3]^=2;
    CHECK(!xr_vsh_lower(xr_vsh_prepare(code,0),c,&matrix));
    test_vsh_op(code[0],add,0,TV(0,26),none,TC(37,26),7,0,0,0,14,0);
    test_vsh_op(code[1],mov,rcc,TC(37,xyzw),none,TC(37,wwww),1,0,8,0,1,0);
    test_vsh_op(code[2],mul,0,TR(12,zzzz),TC(58,zzzz),none,7,0,0,0,2,0);
    test_vsh_op(code[3],mad,0,TR(12,zzzz),TR(1,xxxx),TC(59,xyzw),7,0,0,0,2,0);
    test_vsh_op(code[4],mov,0,TV(1,xyzw),none,none,7,0,0,9,15,0);
    test_vsh_op(code[5],mov,0,TV(2,xyzw),none,none,7,0,0,3,15,0);
    code[5][3]|=1;
    c[37][0]=.125f;c[37][2]=.3f;c[58][2]=3.5f;
    for(int j=-4;j<5;j++){
        c[37][3]=j*.75f;
        if(j==4)code[4][1]^=1; /* Different UV swizzle must decline. */
        Nv2aVshOut actual;
        nv2a_vsh_run(code,0,c,0,fx,&ref);
        xr_vsh_eval(xr_vsh_prepare(code,0),c,fx,&actual);
        CHECK(ref.ok&&actual.ok&&actual.steps==6&&!memcmp(actual.o,ref.o,sizeof ref.o));
    }
#undef TC
#undef TV
#undef TR
}
/* Synthetic three-weight affine draw. Different palette, light, world
 * and projection registers verify role binding independent of addresses. */
static void test_weighted_vsh(void){
    static uint32_t code[NV2A_VSH_SLOTS][4];
    static float c[NV2A_VSH_CONSTANTS][4];
    enum {mov=1,mul=2,add=3,mad=4,dp3=5,dp4=7,minimum=9,maximum=10,arl=13,rcc=3,rsq=4};
    enum {xyzw=27,xyzz=26,x=0,y=85,z=170,w=255,neg=256};
    const TestOperand no={0};
#define R(n,s) ((TestOperand){1,n,s})
#define V(n,s) ((TestOperand){2,n,s})
#define K(n,s) ((TestOperand){3,n,s})
#define TMP(i,op,a,b,d,r,mask) test_vsh_op(code[i],op,0,a,b,d,r,mask,0,0,0,0)
#define OUT(i,op,a,b,d,o,mask) test_vsh_op(code[i],op,0,a,b,d,0,0,0,o,mask,0)
    TMP(0,arl,V(4,x),no,no,0,0);
    TMP(1,mov,V(0,w),no,no,9,1);
    TMP(5,arl,V(4,y),no,no,0,0);
    TMP(6,mov,V(2,w),no,no,0,1);
    for(unsigned j=0;j<3;j++){
        TMP(2+j,mul,V(5,x),K(47+j,xyzw),no,6+j,15);
        TMP(7+j,mad,V(5,y),K(47+j,xyzw),R(6+j,xyzw),6+j,15);
        code[2+j][3]|=2;code[7+j][3]|=2;
        TMP(10+j,mad,V(5,z),K(39+j,xyzw),R(6+j,xyzw),6+j,15);
        TMP(13+j,dp4,V(0,xyzw),R(6+j,xyzw),no,9,8>>j);
        TMP(16+j,dp3,V(2,xyzz),R(6+j,xyzz),no,10,8>>j);
        TMP(20+j,dp3,R(10,xyzz),K(67+j,xyzz),no,0,8>>j);
        c[47+j][j]=1;c[47+j][3]=.5f;
        c[50+j][j]=.5f;c[50+j][(j+1)%3]=.125f;
        c[39+j][j]=.75f;c[39+j][3]=-.25f;
        c[67+j][j]=1;c[67+j][3]=j;
    }
    test_vsh_op(code[19],dp4,mov,R(9,xyzw),K(67,xyzw),V(9,xyzw),2,8,0,9,15,1);
    TMP(23,dp4,R(9,xyzw),K(68,xyzw),no,2,4);
    TMP(24,dp4,R(9,xyzw),K(69,xyzw),no,2,2);
    TMP(25,add,K(71,xyzz),no,R(2,neg|xyzz),3,14);
    OUT(26,dp4,R(9,xyzw),K(28,xyzw),no,0,8);
    TMP(27,dp3,R(3,xyzz),R(3,xyzz),no,3,1);
    OUT(28,dp4,R(9,xyzw),K(29,xyzw),no,0,4);
    test_vsh_op(code[29],dp4,rsq,R(9,xyzw),K(30,xyzw),R(3,w),0,0,1,0,2,0);
    OUT(30,dp4,R(9,xyzw),K(31,xyzw),no,0,1);
    TMP(31,mul,R(3,xyzz),R(1,w),no,3,14);
    test_vsh_op(code[32],dp3,rcc,R(0,xyzz),R(3,xyzz),R(12,w),5,1,8,0,0,0);
    TMP(33,dp4,R(0,xyzw),K(15,xyzw),no,11,8);
    TMP(34,maximum,R(5,w),R(5,neg|w),no,5,1);
    TMP(35,add,K(72,w),no,R(5,neg|w),5,1);
    TMP(36,dp4,R(0,xyzw),K(16,xyzw),no,11,4);
    TMP(37,mul,R(5,w),R(5,w),no,5,8);
    TMP(38,mul,R(5,x),R(5,x),no,5,8);
    TMP(39,mul,R(5,x),R(5,w),no,5,8);
    TMP(40,dp4,R(0,xyzw),K(17,xyzw),no,11,2);
    TMP(41,dp4,R(0,xyzw),K(18,xyzw),no,11,1);
    TMP(42,dp3,R(3,xyzz),R(0,xyzz),no,4,1);
    TMP(43,add,R(0,xyzz),no,R(0,xyzz),4,14);
    TMP(44,mad,R(5,x),K(72,y),K(72,x),5,8);
    OUT(45,mul,R(12,xyzz),K(101,xyzz),no,0,14);
    OUT(46,dp4,R(11,xyzw),R(0,xyzw),no,3,14);
    OUT(47,mad,R(4,xyzz),R(4,w),R(3,neg|xyzz),10,14);
    OUT(48,minimum,R(5,x),K(72,z),no,3,1);
    OUT(49,mad,R(12,xyzz),R(1,x),K(102,xyzz),0,14);
    code[49][3]|=1;
    for(unsigned i=0;i<4;i++){c[28+i][i]=1;c[15+i][i]=.25f;}
    c[31][2]=.5f;c[71][2]=5.f;
    c[72][0]=.25f;c[72][1]=.5f;c[72][2]=.8f;c[72][3]=1.f;
    c[101][0]=320;c[101][1]=-240;c[101][2]=1;
    c[102][0]=320;c[102][1]=240;
    const XrVshProgram *p=xr_vsh_prepare(code,0);
    XrMatrixPlan m;
    bool match=p&&xr_vsh_lower(p,c,&m)&&m.skinned&&m.light==XR_LIGHT_CUBE;
    CHECK(match);
    if(!match)return;
    for(unsigned i=0;i<8;i++){
        float v[16][4]={{.125f*i,-.5f,.25f,1},[2]={.5f,-.5f,.25f,1},
            [4]={.25f,3.f},[5]={.125f*i,.125f,.875f-.125f*i},[9]={.25f,.75f,0,1}};
        Nv2aVshOut ref;nv2a_vsh_run(code,0,c,0,v,&ref);
        uint32_t packed[20];float q[20];
        CHECK(ref.ok&&xr_vsh_skin_pack(&m,c,v,packed));
        memcpy(q,packed,sizeof q);
        CHECK(!memcmp(q,v[0],12)&&q[3]==v[2][2]&&!memcmp(q+4,v[9],8)&&!memcmp(q+14,v[2],8));
        float in[16][4]={{0}},d0[4],t1[3];
        for(unsigned j=0;j<3;j++){
            const float *row=q+(j==0?6:j==1?10:16);
            in[0][j]=hal_kelvin_dp4(row,v[0]);
            in[2][j]=row[0]*q[14]+row[1]*q[15]+row[2]*q[3];
        }
        in[0][3]=in[2][3]=1;
        xr_vsh_light(&m,in,d0,t1);
        CHECK(!memcmp(d0,ref.o[3],16)&&!memcmp(t1,ref.o[10],12));
        float clip[4];
        for(unsigned j=0;j<4;j++)clip[j]=hal_kelvin_dp4(m.rows[j],in[0]);
        for(unsigned j=0;j<3;j++)clip[j]=(clip[j]*m.scale[j])*(1.f/clip[3])+m.offset[j];
        CHECK(!memcmp(clip,ref.o[0],16));
        v[4][0]=150;CHECK(!xr_vsh_skin_pack(&m,c,v,packed));
        v[4][0]=0;v[2][3]=0;CHECK(!xr_vsh_skin_pack(&m,c,v,packed));
    }
    code[7][3]^=2;CHECK(!xr_vsh_lower(xr_vsh_prepare(code,0),c,&m));
    code[7][3]^=2;code[48][1]^=1;CHECK(!xr_vsh_lower(xr_vsh_prepare(code,0),c,&m));
#undef OUT
#undef TMP
#undef K
#undef V
#undef R
}

static void test_vsh_cache(void){
    test_weighted_vsh();
    test_directional_vsh();
    static uint32_t code[NV2A_VSH_SLOTS][4];
    static float c[NV2A_VSH_CONSTANTS][4],in[16][4];
    Nv2aVshOut ref,got;
    CHECK(!xr_vsh_prepare(code,3));
    for(unsigned j=0;j<16;j++)for(unsigned k=0;k<4;k++)in[j][k]=0.25f*(j+k+1);
    for(unsigned mac=0;mac<14;mac++)for(unsigned ilu=0;ilu<8;ilu++){
        code[3][1]=(mac<<21)|(ilu<<25)|(1<<13)|0x1b;
        code[3][2]=(2<<26)|(3<<11)|(0x1b<<17)|(0x1b<<2);
        code[3][3]=(2<<28)|(15<<24)|(7<<16)|0xf800;
        code[4][1]=(1<<21)|0x1b;code[4][2]=(1<<26)|(1<<28);code[4][3]=0xf819;
        const XrVshProgram *p=xr_vsh_prepare(code,3);
        CHECK(p&&p==xr_vsh_prepare(code,3));
        if(!p)continue;
        for(unsigned n=0;n<2;n++){
            for(unsigned k=0;k<4;k++)c[1][k]=n+k+.5f;
            nv2a_vsh_run(code,3,c,0,in,&ref);xr_vsh_eval(p,c,in,&got);
            CHECK(got.ok&&got.steps==ref.steps&&!memcmp(got.o,ref.o,sizeof got.o));
        }
    }
    code[4][3]&=~1u;CHECK(!xr_vsh_prepare(code,3));
    /* Exercise single-lane dot rows independently of the GX2 recognizer. */
    for(unsigned mac=1;mac<=10;mac++)for(unsigned row=0;row<4;row++){
        code[3][1]=(mac<<21)|(1u<<13)|0x1b;
        code[3][2]=(2u<<26)|(0x1bu<<17)|(3u<<11)|(0x55u<<2);
        code[3][3]=(2u<<28)|(0x8000u>>row)|0x801;
        const XrVshProgram *p=xr_vsh_prepare(code,3);
        CHECK(p!=NULL);
        if(!p)continue;
        nv2a_vsh_run(code,3,c,0,in,&ref);xr_vsh_eval(p,c,in,&got);
        CHECK(got.ok&&got.steps==1&&!memcmp(got.o,ref.o,sizeof got.o));
    }
    /* Planar projection with nonzero offset and unequal X/Z. */
    memset(code,0,sizeof code);
    for(unsigned j=0;j<4;j++){
        c[12+j][j]=1;
        code[j][1]=(7u<<21)|((12+j)<<13)|0x1b;
        code[j][2]=(2u<<26)|(0x1bu<<17)|(3u<<11);
        code[j][3]=(0x8000u>>j)|0x800;
    }
    for(unsigned j=0;j<2;j++){
        unsigned reg=j?11:0;
        code[4+j][1]=(3u<<21)|(1u<<13)|(j?0:0xaa);
        code[4+j][2]=(2u<<26)|(0x55u<<2);
        code[4+j][3]=(3u<<28)|(8u<<24)|(reg<<20);
        code[8+j][1]=(2u<<21)|(1u<<13);
        code[8+j][2]=(reg<<28)|(1u<<26)|(3u<<11);
        code[8+j][3]=(0x8000u>>j)|0x850;
    }
    code[6][1]=(2u<<21)|(3u<<25)|(1u<<13)|0x1a;
    code[6][2]=(12u<<28)|(1u<<26)|(0x1au<<17)|(3u<<11)|(255u<<2)|3;
    code[6][3]=(1u<<28)|(8u<<16)|0xe800;
    code[7][1]=(1u<<25)|(9u<<9);code[7][2]=0x1bu<<2;code[7][3]=(2u<<28)|0xf84c;
    code[10][1]=(4u<<21)|(1u<<13)|0x1a;
    code[10][2]=(12u<<28)|(1u<<26)|(1u<<13)|(1u<<11)|(0x1au<<2);
    code[10][3]=(3u<<28)|0xe801;
    XrMatrixPlan matrix={0};
    const XrVshProgram *plan=xr_vsh_prepare(code,0);
    CHECK(xr_vsh_lower(plan,c,&matrix)&&matrix.project_uv1);
    CHECK(xr_vsh_stream_allowed(&matrix,0x21));
    float mods[12][4]={{0}};
    xr_vsh_stream_modifiers(&matrix,mods);
    CHECK(mods[6][0]==matrix.uv1_offset&&mods[6][1]==matrix.uv1_scale&&mods[6][2]==1.f);
    XrMatrixPlan effects={.light=XR_LIGHT_DIFFUSE};
    CHECK(xr_vsh_stream_allowed(&effects,1));
    effects.light=XR_LIGHT_SCROLL;
    CHECK(!xr_vsh_stream_allowed(&effects,0x21));
    effects.light=XR_LIGHT_NONE;effects.twice=true;
    xr_vsh_stream_modifiers(&effects,mods);
    CHECK(mods[6][3]==1.f&&mods[6][2]==0.f);
    effects=(XrMatrixPlan){.light=XR_LIGHT_DIRECTIONAL,.full_specular=true};
    xr_vsh_stream_modifiers(&effects,mods);
    CHECK(mods[6][3]==2.f);
    effects.light=XR_LIGHT_CUBE;
    xr_vsh_stream_modifiers(&effects,mods);
    CHECK(mods[6][3]==2.f);
    CHECK(plan&&xr_vsh_inputs(plan)==((1u<<9)|1u));
    nv2a_vsh_run(code,0,c,0,in,&ref);
    CHECK(ref.ok&&ref.o[10][0]==(in[0][2]+matrix.uv1_offset)*matrix.uv1_scale);
    CHECK(ref.o[10][1]==(in[0][0]+matrix.uv1_offset)*matrix.uv1_scale);
    code[8][2]^=1u<<28;
    CHECK(!xr_vsh_lower(xr_vsh_prepare(code,0),c,&matrix));
}
static void class_copy_test(XrMemory *mem,XrGuestPages *pages,const char *root){
    NV2AState *gpu=xr_nv2a_create(mem);CHECK(gpu!=NULL);if(!gpu)return;
    xr_memory_bind(mem,xr_nv2a_bus(gpu),(XrMmioDevice){0});
    bool init=xr_pb_init(mem,gpu);CHECK(init);if(!init)goto end;
    xr_nv2a_set_guest_pages(gpu,pages);
    char path[512];snprintf(path,sizeof path,"%s/xr-nv2a-classes.log",root);
    FILE *trace=fopen(path,"w");bool tracing=trace&&xr_telemetry_begin(trace);CHECK(tracing);
    uint32_t allocation=0;uint64_t value=0;XrNv2aObject obj;
    CHECK(xr_pages_alloc(pages,0,0x4000,4096,true,&allocation,NULL));if(!allocation)goto shutdown;
    uint32_t phys=allocation&0x0fffffffu,src=phys+0x1000,dst=phys+0x2000,notifier=phys+0x3000,pos=phys;
    const uint32_t classes[]={0x97,0x62,0x39,0x5f,0x9f,0x43,0x19,0x42,0x72,0x89,0x8a,0x12,0x30,0x44,0x52,0x93};
    CHECK(xr_guest_store(mem,0xfd002210,4,0x20));
    for(unsigned i=0;i<sizeof classes/sizeof classes[0];i++){
        CHECK(xr_guest_store(mem,0xfd702000+8*i,4,0x100+i));
        CHECK(xr_guest_store(mem,0xfd702004+8*i,4,0x80010040+i));
        CHECK(xr_guest_store(mem,0xfd700400+16*i,4,classes[i]));
    }
    /* Dedicated DMA objects: read-only, write-only, notifier, read/write. */
    const uint32_t bases[]={src,dst,notifier,src};
    const uint32_t dma_classes[]={2,3,3,0x3d};
    for(unsigned i=0;i<4;i++){
        CHECK(xr_guest_store(mem,0xfd702080+8*i,4,0x200+i));
        CHECK(xr_guest_store(mem,0xfd702084+8*i,4,0x80010060+i));
        CHECK(xr_guest_store(mem,0xfd700600+16*i,4,dma_classes[i]));
        CHECK(xr_guest_store(mem,0xfd700604+16*i,4,0xfff));
        CHECK(xr_guest_store(mem,0xfd700608+16*i,4,bases[i]));
    }
    /* Unknown but valid RAMHT descriptor differs from an absent handle. */
    CHECK(xr_guest_store(mem,0xfd7020a0,4,0x300));
    CHECK(xr_guest_store(mem,0xfd7020a4,4,0x80010070));
    CHECK(xr_guest_store(mem,0xfd700700,4,0xfe));
    CHECK(!xr_nv2a_method(gpu,0,0,0x300));
    CHECK(!xr_nv2a_method(gpu,0,0,0x301));
    for(unsigned i=0;i<sizeof classes/sizeof classes[0];i++)for(unsigned sub=0;sub<8;sub++){
        CHECK(xr_nv2a_method(gpu,sub,0,0x100+i));
        CHECK(xr_pb_subchannel_object(sub,&obj)&&obj.klass==classes[i]);
    }
    CHECK(xr_nv2a_method(gpu,4,0,0x105)&&xr_nv2a_method(gpu,4,0x300,0xcc));
    CHECK(!xr_nv2a_method(gpu,4,0x300,0x100));
    CHECK(xr_nv2a_method(gpu,5,0,0x106)&&xr_nv2a_method(gpu,5,0x300,0x00020001)&&xr_nv2a_method(gpu,5,0x304,0x00100010));
    CHECK(xr_nv2a_method(gpu,6,0,0x108)&&xr_nv2a_method(gpu,6,0x300,0xff804020));
    CHECK(xr_nv2a_method(gpu,7,0,0x10b)&&xr_nv2a_method(gpu,7,0x300,0x40000000));
    uint32_t pat=0;
    CHECK(xr_nv2a_method(gpu,5,0,0x10d)&&xr_nv2a_method(gpu,5,0x300,3)&&xr_nv2a_method(gpu,5,0x304,2)&&
          xr_nv2a_method(gpu,5,0x308,0)&&xr_nv2a_method(gpu,5,0x30c,1));
    CHECK(xr_nv2a_method(gpu,5,0x310,0x12345678)&&xr_nv2a_method(gpu,5,0x314,0xabcdef00)&&
          xr_nv2a_method(gpu,5,0x318,0x55555555)&&xr_nv2a_method(gpu,5,0x31c,0xaaaaaaaa));
    CHECK(xr_pb_method_state(5,0x310,&pat)&&pat==0x12345678&&xr_pb_method_state(5,0x31c,&pat)&&pat==0xaaaaaaaa);
    CHECK(!xr_nv2a_method(gpu,5,0x30c,3)&&xr_pb_method_state(5,0x30c,&pat)&&pat==1);
    CHECK(!xr_nv2a_method(gpu,5,0x320,0));
    uint8_t pattern[64],fill[64],readback[64];
    for(unsigned i=0;i<sizeof pattern;i++)pattern[i]=(uint8_t)(0x80+i);
    memset(fill,0x55,sizeof fill);
    CHECK(xr_memory_ram_write(mem,src,pattern,sizeof pattern)&&xr_memory_ram_write(mem,dst,fill,sizeof fill));
    CHECK(xr_guest_store(mem,notifier+0x1c,4,0xffffffff));
    CHECK(xr_guest_store(mem,0xfd800040,4,phys)&&xr_guest_load(mem,0xfd800044,4,&value)&&value==phys);
#define COPY_PKT(sub,m,p) do{CHECK(xr_guest_store(mem,pos,4,(1u<<18)|((sub)<<13)|(m)));pos+=4;CHECK(xr_guest_store(mem,pos,4,p));pos+=4;}while(0)
    COPY_PKT(2,0,0x102);COPY_PKT(2,0x180,0x202);COPY_PKT(2,0x184,0x200);COPY_PKT(2,0x188,0x201);
    COPY_PKT(2,0x30c,1);COPY_PKT(2,0x310,2);COPY_PKT(2,0x314,8);COPY_PKT(2,0x318,12);
    COPY_PKT(2,0x31c,5);COPY_PKT(2,0x320,3);COPY_PKT(2,0x324,0x101);
    CHECK(xr_guest_store(mem,0xfd800040,4,pos)&&xr_guest_load(mem,0xfd800044,4,&value)&&value==pos);
    CHECK(xr_memory_ram_read(mem,dst,readback,sizeof readback)&&!memcmp(fill,readback,sizeof fill));
    CHECK(xr_guest_load(mem,notifier+0x1c,4,&value)&&value==0xffffffff);
    COPY_PKT(2,0x328,1);
    CHECK(xr_guest_store(mem,0xfd800040,4,pos)&&xr_guest_load(mem,0xfd800044,4,&value)&&value==pos&&!xr_pb_faulted());
    CHECK(xr_memory_ram_read(mem,dst,readback,sizeof readback));
    for(unsigned i=0;i<sizeof readback;i++){
        uint8_t expect=0x55;
        for(unsigned j=0;j<3;j++)if(i>=2+12*j&&i<7+12*j)expect=pattern[1+8*j+(i-2-12*j)];
        CHECK(readback[i]==expect);
    }
    CHECK(xr_guest_load(mem,notifier+0x1c,4,&value)&&value==0);
    CHECK(xr_guest_load(mem,0xfd400100,4,&value)&&(value&0x10000));
    CHECK(xr_guest_store(mem,0xfd400100,4,0x10000)&&xr_guest_load(mem,0xfd400100,4,&value)&&!(value&0x10000));
    /* Binding an aperture does not access it. An unsupported target or
     * out-of-RAM base can be programmed, but actual DMA must fail. */
    CHECK(xr_guest_store(mem,0xfd7020b0,4,0x204)&&xr_guest_store(mem,0xfd7020b4,4,0x80010064));
    CHECK(xr_guest_store(mem,0xfd700640,4,0x30003)&&xr_guest_store(mem,0xfd700644,4,0xfff)&&xr_guest_store(mem,0xfd700648,4,notifier));
    CHECK(xr_nv2a_method(gpu,2,0x180,0x204)&&!xr_nv2a_method(gpu,2,0x328,0));
    CHECK(xr_guest_store(mem,0xfd700640,4,0x20003)&&xr_guest_store(mem,notifier+0x1c,4,0xffffffff));
    CHECK(xr_nv2a_method(gpu,2,0x180,0x204)&&xr_nv2a_method(gpu,2,0x328,0)&&xr_guest_load(mem,notifier+0x1c,4,&value)&&value==0);
    CHECK(xr_guest_store(mem,0xfd700640,4,3)&&xr_guest_store(mem,0xfd700648,4,0x04000000));
    CHECK(xr_nv2a_method(gpu,2,0x180,0x204)&&!xr_nv2a_method(gpu,2,0x328,0));
    CHECK(xr_nv2a_method(gpu,2,0x180,0x202));
    /* Wrong direction, out-of-range last row, nonunit format, page protection. */
    CHECK(xr_nv2a_method(gpu,2,0x184,0x201)&&!xr_nv2a_method(gpu,2,0x328,0)&&xr_nv2a_method(gpu,2,0x184,0x200));
    CHECK(xr_guest_store(mem,notifier+0x1c,4,0xffffffff));
    CHECK(xr_nv2a_method(gpu,2,0x30c,0xffa)&&!xr_nv2a_method(gpu,2,0x328,0));
    CHECK(xr_guest_load(mem,notifier+0x1c,4,&value)&&value==0xffffffff);
    CHECK(xr_nv2a_method(gpu,2,0x30c,1)&&xr_nv2a_method(gpu,2,0x324,0x102)&&!xr_nv2a_method(gpu,2,0x328,0));
    CHECK(xr_nv2a_method(gpu,2,0x324,0x101));
    CHECK(xr_pages_protect(pages,dst,4096,2)&&!xr_nv2a_method(gpu,2,0x328,0)&&xr_pages_protect(pages,dst,4096,4));
    /* Negative pitch and overlapping source/dest rectangles. */
    CHECK(xr_nv2a_method(gpu,2,0x30c,8)&&xr_nv2a_method(gpu,2,0x310,32)&&xr_nv2a_method(gpu,2,0x314,(uint32_t)-8)&&
          xr_nv2a_method(gpu,2,0x318,8)&&xr_nv2a_method(gpu,2,0x31c,4)&&xr_nv2a_method(gpu,2,0x320,2)&&xr_nv2a_method(gpu,2,0x328,0));
    CHECK(xr_memory_ram_read(mem,dst+32,readback,12)&&!memcmp(readback,pattern+8,4)&&!memcmp(readback+8,pattern,4));
    CHECK(xr_nv2a_method(gpu,2,0x188,0x203)&&xr_nv2a_method(gpu,2,0x30c,0)&&xr_nv2a_method(gpu,2,0x310,4)&&
          xr_nv2a_method(gpu,2,0x314,4)&&xr_nv2a_method(gpu,2,0x318,4)&&xr_nv2a_method(gpu,2,0x320,3)&&xr_nv2a_method(gpu,2,0x328,0));
    CHECK(xr_memory_ram_read(mem,src+4,readback,12)&&!memcmp(readback,pattern,12));
    /* Actual SRCCOPY through a bound Surfaces 2D object, both blit classes. */
    CHECK(xr_memory_ram_write(mem,src,pattern,sizeof pattern)&&xr_memory_ram_write(mem,dst,fill,sizeof fill));
    CHECK(xr_nv2a_method(gpu,1,0,0x101)&&xr_nv2a_method(gpu,1,0x184,0x200)&&xr_nv2a_method(gpu,1,0x188,0x201));
    CHECK(xr_nv2a_method(gpu,1,0x300,0x0a)&&xr_nv2a_method(gpu,1,0x304,0x00100010)&&xr_nv2a_method(gpu,1,0x308,0)&&xr_nv2a_method(gpu,1,0x30c,0));
    for(unsigned i=3;i<=4;i++){
        CHECK(xr_nv2a_method(gpu,3,0,0x100+i)&&xr_nv2a_method(gpu,3,0x19c,0x101)&&xr_nv2a_method(gpu,3,0x2fc,3)&&
              xr_nv2a_method(gpu,3,0x300,1)&&xr_nv2a_method(gpu,3,0x304,0x10000)&&xr_nv2a_method(gpu,3,0x308,0x00020002));
        CHECK(xr_memory_ram_read(mem,dst+16,readback,24)&&!memcmp(readback,pattern+4,8)&&!memcmp(readback+16,pattern+20,8));
    }
    if(report)fprintf(report,"nv2a_classes_tested=%u m2mf_copy_bytes=15 m2mf_rows=3 blit_copy_bytes=16\n",(unsigned)(sizeof classes/sizeof classes[0]));
    CHECK(xr_pages_free(pages,allocation,true));
#undef COPY_PKT
shutdown:
    if(tracing){xr_telemetry_heartbeat(0,0,0,false,true);xr_telemetry_end();}
    if(trace)fclose(trace);
    if(tracing){trace=fopen(path,"r");CHECK(trace!=NULL);if(trace){char line[2048];bool found=false,missing=false;
        while(fgets(line,sizeof line,trace)){
            found|=strstr(line,"nv2a_first_unsupported")&&strstr(line,"method=0000")&&strstr(line,"class=00fe");
            missing|=strstr(line,"nv2a_method accepted=0")&&strstr(line,"data=00000301")&&strstr(line,"unknown=0 class=ffff");
        }
        fclose(trace);CHECK(found&&missing);
    }}
    xr_pb_shutdown();
end:
    xr_memory_bind(mem,(XrMmioDevice){0},(XrMmioDevice){0});xr_nv2a_destroy(gpu);
}
static void object_setup_test(XrMemory *mem,XrGuestPages *pages,const char *root){
    NV2AState *gpu=xr_nv2a_create(mem);CHECK(gpu!=NULL);if(!gpu)return;
    xr_memory_bind(mem,xr_nv2a_bus(gpu),(XrMmioDevice){0});
    bool init=xr_pb_init(mem,gpu);CHECK(init);if(!init)goto end;
    xr_nv2a_set_guest_pages(gpu,pages);
    char tracepath[512];snprintf(tracepath,sizeof tracepath,"%s/xr-nv2a-objects.log",root);
    FILE *trace=fopen(tracepath,"w");bool tracing=trace&&xr_telemetry_begin(trace);CHECK(tracing);
    uint32_t dma=0;uint64_t v=0;XrNv2aObject obj;
    CHECK(xr_pages_alloc(pages,0,4096,4096,true,&dma,NULL));if(!dma)goto shutdown;
    uint32_t phys=dma&0x0fffffffu,pos=phys;
    /* RAMHT at RAMIN+0x2000, includes a foreign channel with same handle. */
    CHECK(xr_guest_store(mem,0xfd002210,4,0x20));
    const uint32_t entries[][2]={{0x0d,0x81010021},{0x0d,0x80010020},
        {0x0e,0x80010021},{0x0f,0x80010022},{0x33,0x00010020}};
    for(unsigned i=0;i<sizeof entries/sizeof entries[0];i++){
        CHECK(xr_guest_store(mem,0xfd702000+8*i,4,entries[i][0]));
        CHECK(xr_guest_store(mem,0xfd702004+8*i,4,entries[i][1]));
    }
    CHECK(xr_guest_store(mem,0xfd700200,4,0x97));
    CHECK(xr_guest_store(mem,0xfd700210,4,0x62));
    CHECK(xr_guest_store(mem,0xfd700220,4,0x3d));
    CHECK(xr_guest_store(mem,0xfd700224,4,XR_RAM_BYTES-1));
    CHECK(xr_guest_store(mem,0xfd700228,4,0));
    CHECK(xr_nv2a_resolve_object(gpu,0x0d,&obj)&&obj.klass==0x97&&obj.instance==0x20);
    CHECK(!xr_nv2a_resolve_object(gpu,0x33,&obj)&&!xr_nv2a_resolve_object(gpu,0x1234,&obj));
    CHECK(xr_guest_store(mem,0xfd702028,4,0x0d)&&xr_guest_store(mem,0xfd70202c,4,0x80010021));
    CHECK(!xr_nv2a_resolve_object(gpu,0x0d,&obj));
    CHECK(xr_guest_store(mem,0xfd70202c,4,0));
    CHECK(xr_guest_store(mem,0xfd800040,4,phys)&&xr_guest_load(mem,0xfd800044,4,&v)&&v==phys);
#define PACKET(sub,m,p) do{CHECK(xr_guest_store(mem,pos,4,(1u<<18)|((sub)<<13)|(m)));pos+=4;CHECK(xr_guest_store(mem,pos,4,p));pos+=4;}while(0)
    PACKET(0,0,0x0d);
    for(unsigned i=1;i<8;i++)PACKET(i,0,0x0e);
    for(uint32_t m=0x180;m<=0x1a8;m+=4)if(m!=0x18c)PACKET(0,m,0x0f);
    PACKET(7,0x184,0x0f);PACKET(7,0x188,0x0f);
    PACKET(7,0x300,0x0a);PACKET(7,0x304,0x10001000);
    PACKET(7,0x308,0x8000);PACKET(7,0x30c,0x9000);
    const uint32_t state[][2]={{0x200,640u<<16},{0x204,480u<<16},{0x208,0x128},
        {0x20c,0x0a000a00},{0x210,0x10000},{0x214,0x20000},
        {0x2c0,639u<<16},{0x2e0,479u<<16},{0xa20,0x43a00000},{0xaf0,0x43a00000},
        {0x300,0},{0x304,0},{0x308,0},{0x30c,1},{0x32c,0},{0x344,1},{0x348,0},
        {0x350,0x8006},{0x354,0x207},{0x358,0x01010101},{0x35c,1},{0x360,0xff},
        {0x368,0},{0x36c,0xff},{0x370,0x1e00},{0x39c,0x405},{0x3a0,0x901},
        {0x260,0},{0x288,0},{0x1e60,1},{0x1e70,0},{0x1b0c,0},
        {0x1b4c,0},{0x1b04,0},{0x1b08,0},{0x1720,0x8000},{0x1760,0x1042},{0x1d90,0xff000000},
        {0x1d98,639u<<16},{0x1d9c,479u<<16},{0x120,0},{0x124,0},{0x128,2}};
    for(unsigned i=0;i<sizeof state/sizeof state[0];i++)PACKET(0,state[i][0],state[i][1]);
    PACKET(0,0x1d6c,0x5000);PACKET(0,0x1d70,0x89abcdef);
    PACKET(0,0x1d4,0x89abcdef);PACKET(0,0x50,0x11223344);
    while(pos-phys<0x280)PACKET(0,0x100,0);
    CHECK(pos-phys==0x280);
    CHECK(xr_guest_store(mem,0xfd800040,4,pos)&&xr_guest_load(mem,0xfd800044,4,&v)&&v==pos&&!xr_pb_faulted());
    CHECK(xr_guest_load(mem,0xfd003244,4,&v)&&v==pos);
    CHECK(xr_guest_load(mem,0xfd850048,4,&v)&&v==0);
    CHECK(xr_guest_load(mem,0xfd800048,4,&v)&&v==0x11223344);
    CHECK(xr_guest_load(mem,0x5000,4,&v)&&v==0x89abcdef);
    uint32_t stored=0;
    for(unsigned i=0;i<8;i++)CHECK(xr_pb_subchannel_object(i,&obj)&&obj.klass==(i?0x62:0x97));
    CHECK(xr_pb_method_state(0,0x194,&stored)&&stored==0x0f);
    CHECK(xr_pb_method_state(7,0x304,&stored)&&stored==0x10001000);
    CHECK(xr_pb_method_state(0,0x360,&stored)&&stored==0xff);
    CHECK(!xr_pb_method_state(0,0x18c,&stored));
    if(report)fprintf(report,"nv2a_setup_words=%u dma_get=%08x dma_put=%08x\n",(pos-phys)/4,(uint32_t)(xr_guest_load(mem,0xfd800044,4,&v)?v:0),pos);
    if(tracing)xr_telemetry_heartbeat(0,0,0,false,true);
    /* Reproduce the high report address from a low-window spill. */
    XrGuestPages *high=xr_pages_create(mem,0x03f97000,4096);
    CHECK(high!=NULL);
    if(high){
        uint32_t page=0;
        xr_nv2a_set_guest_pages(gpu,high);
        CHECK(xr_guest_store(mem,0xfd700220,4,0x2003d));
        CHECK(xr_nv2a_method(gpu,0,0x1a8,0x0f));
        CHECK(!xr_nv2a_method(gpu,0,0x17d0,0x03f97000));
        CHECK(xr_pages_alloc_low_spill(high,4096,0,4096,&page)&&page==0x83f97000);
        CHECK(xr_guest_store(mem,0x00f9700c,4,0xabcdef01));
        CHECK(xr_guest_store(mem,page+12,4,0xffffffff));
        CHECK(xr_nv2a_method(gpu,0,0x17c8,1)&&xr_nv2a_method(gpu,0,0x17cc,1));
        CHECK(xr_nv2a_method(gpu,0,0x17d0,0x03f97000));
        CHECK(xr_guest_load(mem,page+12,4,&v)&&!v);
        CHECK(xr_guest_load(mem,page+8,4,&v)&&v);
        CHECK(xr_guest_load(mem,0x00f9700c,4,&v)&&v==0xabcdef01);
        CHECK(xr_pages_free(high,page,true));
        CHECK(xr_pages_alloc_contiguous_range(high,4096,0,XR_RAM_BYTES-1,4096,&page));
        CHECK(!xr_nv2a_method(gpu,0,0x17d0,0x03f97000));
        CHECK(xr_pages_free(high,page,true));
        xr_nv2a_set_guest_pages(gpu,pages);
        xr_pages_destroy(high);
        CHECK(xr_guest_store(mem,0xfd700220,4,0x3d)&&xr_nv2a_method(gpu,0,0x1a8,0x0f));
    }
    /* Kelvin REPORT is 1a8, independent of the color DMA at 194. */
    CHECK(xr_guest_store(mem,0x511c,4,0xffffffff));
    CHECK(xr_nv2a_method(gpu,0,0x17c8,1));
    CHECK(xr_nv2a_method(gpu,0,0x17cc,1));
    CHECK(!xr_nv2a_method(gpu,0,0x17d0,0x02005110));
    CHECK(!xr_nv2a_method(gpu,0,0x17d0,0x01005114));
    CHECK(xr_guest_load(mem,0x511c,4,&v)&&v==0xffffffffu);
    CHECK(xr_nv2a_method(gpu,0,0x17d0,0x01005110));
    CHECK(xr_guest_load(mem,0x5110,8,&v)&&v);
    CHECK(xr_guest_load(mem,0x5118,4,&v)&&v);
    CHECK(xr_guest_load(mem,0x511c,4,&v)&&!v);
    CHECK(xr_nv2a_method(gpu,0,0x17cc,0));
    CHECK(xr_nv2a_method(gpu,0,0x17c8,1));
    CHECK(xr_nv2a_method(gpu,0,0x17d0,0x01005110));
    CHECK(xr_guest_load(mem,0x5118,4,&v)&&!v);
    CHECK(xr_nv2a_method(gpu,0,0x1a8,0));
    CHECK(!xr_nv2a_method(gpu,0,0x17d0,0x01005110));
    CHECK(xr_guest_store(mem,0xfd700228,4,0x2000));
    CHECK(xr_nv2a_method(gpu,0,0x1a8,0x0f));
    CHECK(xr_guest_store(mem,0x711c,4,0xffffffff));
    CHECK(xr_nv2a_method(gpu,0,0x17d0,0x01005110));
    CHECK(xr_guest_load(mem,0x711c,4,&v)&&!v);
    CHECK(xr_guest_store(mem,0xfd700228,4,0));
    CHECK(xr_nv2a_method(gpu,0,0x1a8,0x0f));
    const struct nv2a_pb_vsh *xf=nv2a_pb_vsh_state();
    CHECK(xr_nv2a_method(gpu,0,0xa50,0x3f800000)&&xr_nv2a_method(gpu,0,0xa54,0x40000000)&&
          xr_nv2a_method(gpu,0,0xa58,0x40400000)&&xr_nv2a_method(gpu,0,0xa5c,0x3f800000));
    CHECK(xf->c[0x38][0]==1.f&&xf->c[0x38][1]==2.f&&xf->c[0x38][2]==3.f&&xf->c[0x38][3]==1.f);
    CHECK(xr_nv2a_method(gpu,0,0x9d8,0x40800000)&&xf->c[0x39][2]==4.f);
    CHECK(xr_nv2a_method(gpu,0,0xa20,0x3f800000)&&xf->vp_off[0]==1.f&&xf->c[0x3b][0]==1.f);
    CHECK(xr_nv2a_method(gpu,0,0xaf4,0x40000000)&&xf->vp_scale[1]==2.f&&xf->c[0x3a][1]==2.f);
    CHECK(xr_nv2a_method(gpu,0,0x4c0,0x40400000)&&xf->c[0x10][0]==3.f);
    CHECK(xr_nv2a_method(gpu,0,0x1710,0)&&xr_pb_method_state(0,0x1710,&stored)&&stored==0);
    CHECK(!xr_nv2a_method(gpu,0,0x1710,1)&&xr_pb_method_state(0,0x1710,&stored)&&stored==0);
    CHECK(xr_nv2a_method(gpu,0,0x16bc,1)&&xr_pb_method_state(0,0x16bc,&stored)&&stored==1);
    CHECK(!xr_nv2a_method(gpu,0,0x16bc,2)&&xr_pb_method_state(0,0x16bc,&stored)&&stored==1);
    CHECK(xr_nv2a_method(gpu,0,0x16bc,0)&&xr_pb_method_state(0,0x16bc,&stored)&&stored==0);
    CHECK(xr_nv2a_method(gpu,0,0x1d80,1)&&xr_pb_method_state(0,0x1d80,&stored)&&stored==1);
    CHECK(!xr_nv2a_method(gpu,0,0x1d80,2)&&xr_pb_method_state(0,0x1d80,&stored)&&stored==1);
    CHECK(xr_nv2a_method(gpu,0,0x1d80,0)&&xr_pb_method_state(0,0x1d80,&stored)&&stored==0);
    CHECK(xr_nv2a_method(gpu,0,0x1d8c,0x12345678)&&xf->zclear==0x12345678);
    CHECK(xr_nv2a_method(gpu,0,0x1d90,0xaabbccdd)&&nv2a_pb_gpu_state()->clear_color==0xaabbccdd);
    CHECK(xr_nv2a_method(gpu,0,0x1d98,0x00400008)&&nv2a_pb_gpu_state()->clear_rect_h==0x00400008);
    CHECK(xr_nv2a_method(gpu,0,0x1d9c,0x00800010)&&nv2a_pb_gpu_state()->clear_rect_v==0x00800010);
    CHECK(xr_nv2a_method(gpu,0,0x1ea4,100)&&xf->cload==100);
    CHECK(xr_nv2a_method(gpu,0,0xb80,0x3f800000)&&xr_nv2a_method(gpu,0,0xb84,0x40000000)&&
          xr_nv2a_method(gpu,0,0xb88,0x40400000)&&xr_nv2a_method(gpu,0,0xb8c,0x40800000));
    CHECK(xf->cload==101&&xf->c[100][0]==1.f&&xf->c[100][1]==2.f&&xf->c[100][2]==3.f&&xf->c[100][3]==4.f);
    CHECK(xr_nv2a_method(gpu,0,0x1ea4,NV2A_VSH_CONSTANTS-1)&&xr_nv2a_method(gpu,0,0xb8c,0)&&
          !xr_nv2a_method(gpu,0,0xb80,0)&&!xr_nv2a_method(gpu,0,0x1ea4,NV2A_VSH_CONSTANTS));
    CHECK(xr_nv2a_method(gpu,0,0x1e9c,5)&&xr_nv2a_method(gpu,0,0xb00,0x12345678)&&
          xr_nv2a_method(gpu,0,0xb0c,0xabcdef01)&&xf->prog[5][0]==0x12345678&&xf->prog[5][3]==0xabcdef01&&xf->load==6);
    CHECK(xr_nv2a_method(gpu,0,0x1ea0,5)&&xf->start==5&&!xr_nv2a_method(gpu,0,0x1ea0,NV2A_VSH_SLOTS));
    CHECK(xr_nv2a_method(gpu,0,0x194c,0xff0080ff)&&xf->inl[3][0]==1.f&&xf->inl[3][1]==128.f/255.f&&xf->inl[3][2]==0.f&&xf->inl[3][3]==1.f);
    CHECK(xr_nv2a_method(gpu,0,0x1888,0x3f800000)&&xr_nv2a_method(gpu,0,0x188c,0x40000000)&&xf->inl[1][0]==1.f&&xf->inl[1][1]==2.f&&xf->inl[1][3]==1.f);
    CHECK(xr_nv2a_method(gpu,0,0x1908,0x0002ffff)&&xf->inl[2][0]==-1.f&&xf->inl[2][1]==2.f);
    CHECK(xr_nv2a_method(gpu,0,0x1984,0xfffd0004)&&xf->inl[0][2]==4.f&&xf->inl[0][3]==-3.f);
    CHECK(xr_nv2a_method(gpu,0,0x1afc,0x40400000)&&xf->inl[15][3]==3.f);
    CHECK(xr_nv2a_method(gpu,0,0x1e94,6)&&xf->mode==6&&xr_pb_method_state(0,0x1e94,&stored)&&stored==6);
    CHECK(!xr_nv2a_method(gpu,0,0x1e94,7)&&xf->mode==6&&xr_pb_method_state(0,0x1e94,&stored)&&stored==6);
    CHECK(xr_nv2a_method(gpu,0,0x1e94,4)&&xf->mode==4&&xr_nv2a_method(gpu,0,0x1e94,0)&&xf->mode==0);
    CHECK(xr_nv2a_method(gpu,0,0x380,0)&&xr_pb_method_state(0,0x380,&stored)&&stored==0);
    CHECK(xr_nv2a_method(gpu,0,0x380,8)&&xr_pb_method_state(0,0x380,&stored)&&stored==8);
    CHECK(xr_nv2a_method(gpu,0,0x37c,0x1d01)&&!xr_nv2a_method(gpu,0,0x37c,0x1d02)&&xr_pb_method_state(0,0x37c,&stored)&&stored==0x1d01);
    CHECK(xr_nv2a_method(gpu,0,0x38c,0x1b02)&&xr_nv2a_method(gpu,0,0x390,0x1b01)&&!xr_nv2a_method(gpu,0,0x390,0x1b03)&&xr_pb_method_state(0,0x390,&stored)&&stored==0x1b01);
    CHECK(xr_nv2a_method(gpu,0,0x36c,0xffffffffu)&&xf->stencil_rmask==0xff&&xr_pb_method_state(0,0x36c,&stored)&&stored==0xffffffffu);
    CHECK(xr_nv2a_method(gpu,0,0x360,0xffffffffu)&&xf->stencil_wmask==0xff);
    CHECK(xr_nv2a_method(gpu,0,0x368,0x12345678u)&&xf->stencil_ref==0x78);
    CHECK(xr_nv2a_method(gpu,0,0x340,0xffffffffu)&&xf->atest_ref==0xff);
    CHECK(xr_nv2a_method(gpu,0,0x36c,0x87654321u)&&xf->stencil_rmask==0x21);
    CHECK(xr_nv2a_method(gpu,0,0x9f8,4)&&xr_pb_method_state(0,0x9f8,&stored)&&stored==4);
    CHECK(!xr_nv2a_method(gpu,0,0x9f8,0x100)&&xr_pb_method_state(0,0x9f8,&stored)&&stored==4);
    CHECK(xr_nv2a_method(gpu,0,0x9f8,0xf)&&xr_pb_method_state(0,0x9f8,&stored)&&stored==0xf);
    CHECK(xr_nv2a_method(gpu,0,0x147c,1)&&xr_pb_method_state(0,0x147c,&stored)&&stored==1);
    CHECK(!xr_nv2a_method(gpu,0,0x147c,2)&&xr_pb_method_state(0,0x147c,&stored)&&stored==1);
    for(unsigned i=0;i<32;i++)CHECK(xr_nv2a_method(gpu,0,0x1480+i*4,0x12340000+i)&&xr_pb_method_state(0,0x1480+i*4,&stored)&&stored==0x12340000+i);
    CHECK(xr_nv2a_method(gpu,0,0x147c,0)&&xr_pb_method_state(0,0x147c,&stored)&&stored==0);
    CHECK(xr_nv2a_method(gpu,0,0x17c4,1)&&xr_pb_method_state(0,0x17c4,&stored)&&stored==1);
    CHECK(!xr_nv2a_method(gpu,0,0x17c4,2)&&xr_pb_method_state(0,0x17c4,&stored)&&stored==1);
    CHECK(xr_nv2a_method(gpu,0,0x17c4,0)&&xr_pb_method_state(0,0x17c4,&stored)&&stored==0);
    CHECK(xr_nv2a_method(gpu,0,0x1d84,1)&&xr_pb_method_state(0,0x1d84,&stored)&&stored==1);
    CHECK(xr_nv2a_method(gpu,0,0x1d84,2)&&xr_pb_method_state(0,0x1d84,&stored)&&stored==2);
    CHECK(xr_nv2a_method(gpu,0,0x1d84,3)&&xr_pb_method_state(0,0x1d84,&stored)&&stored==3);
    CHECK(!xr_nv2a_method(gpu,0,0x1d84,4)&&xr_pb_method_state(0,0x1d84,&stored)&&stored==3);
    CHECK(xr_nv2a_method(gpu,0,0x1d84,0)&&xr_pb_method_state(0,0x1d84,&stored)&&stored==0);
    /* No accepting nonexistent handles, unimplemented class methods, or
     * out-of-range semaphore writes. Preserve previous state on rejection. */
    CHECK(!xr_nv2a_method(gpu,0,0,0x1234)&&xr_pb_subchannel_object(0,&obj)&&obj.klass==0x97);
    CHECK(!xr_nv2a_method(gpu,0,0x194,0x0d));
    CHECK(!xr_nv2a_method(gpu,7,0x18c,0x0f));
    CHECK(xr_nv2a_method(gpu,0,0x1d6c,XR_RAM_BYTES));
    CHECK(!xr_nv2a_method(gpu,0,0x1d70,0));
    uint32_t old=pos;PACKET(0,0x1ffc,0);
    CHECK(xr_guest_store(mem,0xfd800040,4,pos)&&xr_guest_load(mem,0xfd800044,4,&v)&&v==old&&xr_pb_faulted());
    CHECK(xr_pages_free(pages,dma,true));
#undef PACKET
shutdown:
    if(tracing){xr_telemetry_heartbeat(0,0,0,false,true);xr_telemetry_end();}
    if(trace)fclose(trace);
    if(tracing){trace=fopen(tracepath,"r");CHECK(trace!=NULL);if(trace){
        char line[2048];bool done=false,counts=false,unknown=false;
        while(fgets(line,sizeof line,trace)){
            done|=strstr(line,"status=done mode=physical")&&strstr(line,"words=160");
            counts|=strstr(line,"pb_accepted=1 pb_rejected=0")&&strstr(line,"nv2a_accepted=80 nv2a_rejected=0");
            unknown|=strstr(line,"method=018c")&&strstr(line,"nv2a_first_unsupported")&&strstr(line,"class=0062");
        }
        fclose(trace);CHECK(done&&counts&&unknown);
    }}
    xr_pb_shutdown();
end:
    xr_memory_bind(mem,(XrMmioDevice){0},(XrMmioDevice){0});xr_nv2a_destroy(gpu);
}
int main(void){WHBProcInit();if(!WHBMountSdCard()){WHBProcShutdown();return 2;}
    char path[512];const char *root=WHBGetSdCardMountPath();snprintf(path,sizeof path,"%s/xr-runtime-subset.txt",root);report=fopen(path,"w");
    {
        char boot_path[512],line[1024];
        snprintf(boot_path,sizeof boot_path,"%s/xr-startup-test.log",root);
        FILE *out=fopen(boot_path,"w");
        CHECK(out&&xr_boot_log_start(out));
        if(out){
            CHECK(xr_telemetry_begin(out));
            xr_boot_stage("before_allocation");
            char sample[256]={0};
            xr_boot_event("sample",sample,sizeof sample);
            xr_boot_event("unavailable",NULL,4096);
            xr_boot_stage("GX2SwapScanBuffers.ready");
            xr_boot_event("late",sample,sizeof sample);
            /* The empty WHB swap must not end guest-start diagnostics. */
            xr_telemetry_kernel_begin(255);
            xr_boot_stage("child.attached");
            xr_telemetry_kernel_end(255,true,0);
            xr_telemetry_partition0_opened();
            CHECK(!xr_telemetry_full_trace());
            for(unsigned i=0;i<8192;i++)xr_telemetry_icall(0x123456,0x30000,0x1000,0);
            xr_telemetry_vfs(false,190,"D:\\test\"\n",0);
            xr_boot_stage("guest_frame.presented");
            xr_boot_stage("too_late");
            CHECK(xr_boot_trace_write(1,48)&&!xr_boot_trace_write(2,48));
            xr_telemetry_nv_doorbell(0x10c,0xd0,0x11c,"submit","pending",0,0);
            xr_boot_scanout("next_tick",1,false);
            xr_telemetry_nv_doorbell(0x10c,0x10c,0x11c,"done","physical",15,0);
            xr_boot_scanout("presented",2,true);
            xr_boot_scanout("next_tick",2,false);
            xr_boot_scanout("waiting_for_geometry",2,true);
            xr_telemetry_end();fclose(out);
            CHECK(xr_boot_trace_write(47,48)&&!xr_boot_trace_write(48,48));
            FILE *in=fopen(boot_path,"r");CHECK(in!=NULL);
            if(in){
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"stage=main.enter"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"unbuffered=1"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"stage=before_allocation"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"sample bytes=256")&&strstr(line,"ok=1"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"unavailable bytes=4096")&&strstr(line,"ok=0"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"GX2SwapScanBuffers.ready"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"kernel_enter ordinal=255"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"stage=child.attached"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"kernel_return ordinal=255 dispatched=1 eax=00000000"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"partition0 mode=bounded"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"icall target=00123456"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"path=\"D:\\\\test\\\"\\x0a\""));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"stage=guest_frame.presented"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"status=submit"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"phase=next_tick presented=1 ticked=0")&&
                      strstr(line,"put=0000010c get=000000d0 pending=1"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"status=done"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"phase=presented presented=2 ticked=1")&&
                      strstr(line,"put=0000010c get=0000010c pending=0 words=15"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"phase=next_tick presented=2 ticked=0")&&
                      strstr(line,"pending=0")&&strstr(line,"kernel_calls=1 kernel_returns=1"));
                CHECK(fgets(line,sizeof line,in)&&strstr(line,"phase=waiting_for_geometry presented=2")&&
                      strstr(line,"elapsed_ms=")&&strstr(line,"kernel_last=255 kernel_return=255")&&
                      strstr(line,"vfs_calls=1 vfs_returns=0"));
                CHECK(!fgets(line,sizeof line,in));fclose(in);
            }
        }
    }
    XrMemory mem={0};CHECK(xr_memory_init(&mem));XrMounts mounts={root,root,root,root};XrNt *nt=xr_nt_create(&mounts);CHECK(nt!=NULL);
    XrGuestPages *pages=xr_pages_create(&mem,0x200000,0x200000);CHECK(pages!=NULL);
    if(!mem.ram||!nt||!pages)goto finish;
    uint32_t a=0,b=0,n=0;uint64_t v=0;
    CHECK(xr_pages_alloc(pages,0,4097,65536,true,&a,&n)&&a==0x80200000&&n==8192);
    CHECK(xr_pages_alloc(pages,0,4096,4096,false,&b,&n)&&b==0x202000&&n==4096);
    CHECK(xr_guest_store(&mem,a,4,0xdeadbeef)&&xr_guest_load(&mem,a&0x7fffffff,4,&v)&&v==0xdeadbeef);
    CHECK(!xr_pages_free(pages,a+4096,true));CHECK(!xr_pages_free(pages,a,false));CHECK(xr_pages_free(pages,a,true));
    CHECK(!xr_pages_free(pages,a,true));CHECK(xr_pages_alloc(pages,0,4096,4096,true,&a,NULL));CHECK(xr_guest_load(&mem,a,4,&v)&&v==0);CHECK(xr_pages_free(pages,a,true));CHECK(xr_pages_free(pages,b,false));
    CHECK(!xr_pages_alloc(pages,0,0x201000,4096,false,&a,NULL));
    XrHandle sem=0,ev=0;int64_t poll=0;uint32_t prev=0;
    CHECK(xr_nt_create_semaphore(nt,1,2,&sem)==XR_NT_OK);CHECK(xr_nt_create_event(nt,false,false,&ev)==XR_NT_OK);
    uint32_t ids[]={sem,ev};CHECK(xr_nt_wait_many(nt,ids,2,false,true,&poll)==XR_NT_TIMEOUT);
    CHECK(xr_nt_wait(nt,sem,&poll)==XR_NT_OK);CHECK(xr_nt_wait(nt,sem,&poll)==XR_NT_TIMEOUT);
    CHECK(xr_nt_release_semaphore(nt,sem,2,&prev)==XR_NT_OK&&prev==0);CHECK(xr_nt_release_semaphore(nt,sem,1,&prev)==XR_NT_SEMAPHORE_LIMIT);
    CHECK(xr_nt_set_event(nt,ev,NULL)==XR_NT_OK);CHECK(xr_nt_wait_many(nt,ids,2,false,true,&poll)==XR_NT_OK);
    CHECK(xr_nt_set_event(nt,ev,NULL)==XR_NT_OK);CHECK(xr_nt_wait_many(nt,ids,2,false,false,&poll)==0);CHECK(xr_nt_wait_many(nt,ids,2,false,false,&poll)==1);
    CHECK(xr_nt_wait_many(nt,ids,2,false,false,&poll)==XR_NT_TIMEOUT);
    uint32_t dup[]={sem,sem};CHECK(xr_nt_wait_many(nt,dup,2,false,true,&poll)==XR_NT_INVALID_PARAMETER);
    WaitJob w={.nt=nt,.ids={sem,ev}};OSInitEvent(&w.ready,false,OS_EVENT_MODE_MANUAL);XrThread *t=xr_thread_start(wait_job,&w,65536,16);CHECK(t!=NULL);
    if(t){OSWaitEvent(&w.ready);CHECK(xr_nt_set_event(nt,ev,NULL)==XR_NT_OK);CHECK(xr_nt_release_semaphore(nt,sem,1,NULL)==XR_NT_OK);CHECK(xr_thread_join(&t,NULL)&&w.result==XR_NT_OK);}
    CHECK(xr_nt_close(nt,sem)==XR_NT_OK);CHECK(xr_nt_close(nt,ev)==XR_NT_OK);
    CondJob cj={0};xr_device_cond_init(&cj.cond);OSInitMutex(&cj.mutex);OSInitEvent(&cj.ready,false,OS_EVENT_MODE_MANUAL);
    OSLockMutex(&cj.mutex);uint32_t ms=2;uint64_t before=xr_monotonic_ns();CHECK(!xr_device_cond_wait(&cj.cond,&cj.mutex,&ms));CHECK(xr_monotonic_ns()>=before+1000000);OSUnlockMutex(&cj.mutex);
    t=xr_thread_start(cond_job,&cj,65536,16);CHECK(t!=NULL);if(t){OSWaitEvent(&cj.ready);OSLockMutex(&cj.mutex);xr_device_cond_signal(&cj.cond,false);OSUnlockMutex(&cj.mutex);CHECK(xr_thread_join(&t,NULL)&&cj.result);}
    XrImports r={&mem,nt,pages};uint32_t res=0;CHECK(xr_import_ordinal("NtClose")==187&&xr_import_ordinal("NoSuchImport")==0);
    CHECK(invoke(&r,165,(uint32_t[]){4096},1,&res)&&res==0x80200000);CHECK(invoke(&r,171,(uint32_t[]){res},1,&res)&&res==0);
    CHECK(xr_guest_store(&mem,0x1200,4,0)&&xr_guest_store(&mem,0x1204,4,6000));
    CHECK(invoke(&r,184,(uint32_t[]){0x1200,0,0x1204,0x3000,4},5,&res)&&res==0);CHECK(xr_guest_load(&mem,0x1204,4,&v)&&v==8192);
    CHECK(xr_guest_store(&mem,0x1204,4,0));CHECK(invoke(&r,199,(uint32_t[]){0x1200,0x1204,0x8000},3,&res)&&res==0);
    CHECK(invoke(&r,189,(uint32_t[]){0x1220,0,1,1},4,&res)&&res==0);CHECK(xr_guest_load(&mem,0x1220,4,&v));ev=(XrHandle)v;
    CHECK(xr_guest_store(&mem,0x1230,8,0));CHECK(invoke(&r,233,(uint32_t[]){ev,0,0x1230},3,&res)&&res==0);
    CHECK(invoke(&r,233,(uint32_t[]){ev,0,0x1230},3,&res)&&res==XR_NT_TIMEOUT);CHECK(invoke(&r,187,(uint32_t[]){ev},1,&res)&&res==0);
    XrImportFrame unknown={0x12345678,0x1000};CHECK(!xr_import_dispatch(&r,65535,&unknown)&&unknown.esp==0x1000&&unknown.eax==0x12345678);
    NV2AState *gpu=xr_nv2a_create(&mem);CHECK(gpu!=NULL);
    if(gpu){xr_memory_bind(&mem,xr_nv2a_bus(gpu),(XrMmioDevice){0});
        uint32_t alias=0,second=0;uint8_t le[4]={0,0,1,0},out[4]={0};
        CHECK(xr_import_ordinal("MmMapIoSpace")==177&&xr_import_ordinal("MmUnmapIoSpace")==183&&xr_import_ordinal("MmClaimGpuInstanceMemory")==168);
        CHECK(invoke(&r,177,(uint32_t[]){XR_NV2A_BASE,0x1000000,0x204},3,&alias)&&alias>=XR_MMIO_ALIAS_BASE&&alias<XR_MMIO_ALIAS_END);
        CHECK(xr_memory_resolved_mmio_region(&mem,alias+0x100410,4)==XR_MMIO_NV2A);
        CHECK(xr_guest_load(&mem,alias,4,&v)&&v==0x02a000a3);
        CHECK(!xr_ram_span(&mem,alias,4)&&!xr_memory_access(&mem,alias,4,XR_ACCESS_READ)&&!xr_memory_ram_read(&mem,alias,out,4));
        CHECK(xr_memory_write(&mem,alias+0x100410,le,4)&&xr_memory_read(&mem,alias+0x100410,out,4)&&!memcmp(out,(uint8_t[4]){0},4));
        CHECK(xr_guest_store(&mem,alias+0x100412,1,0x57)&&xr_guest_load(&mem,0xfd100410,4,&v)&&v==0x560000);
        CHECK(!xr_guest_load(&mem,alias+0xffffff,2,&v));
        CHECK(invoke(&r,177,(uint32_t[]){0xfd680505,3,2},3,&second)&&second!=0&&(second&4095)==0x505);
        CHECK(xr_guest_store(&mem,0xfd680505,1,0x73)&&xr_guest_load(&mem,second,1,&v)&&v==0x73&&!xr_guest_store(&mem,second,1,0x12));
        CHECK(!xr_guest_load(&mem,second+2,2,&v)&&!xr_guest_load(&mem,second-1,1,&v));
        CHECK(invoke(&r,183,(uint32_t[]){second,4},2,&res)&&res==XR_NT_INVALID_PARAMETER);
        CHECK(invoke(&r,183,(uint32_t[]){second,3},2,&res)&&res==0&&!xr_guest_load(&mem,second,1,&v));
        CHECK(invoke(&r,177,(uint32_t[]){0xfdffffff,2,4},3,&res)&&!res);
        CHECK(invoke(&r,177,(uint32_t[]){XR_NV2A_BASE,0,4},3,&res)&&!res);
        CHECK(invoke(&r,177,(uint32_t[]){XR_NV2A_BASE,4,1},3,&res)&&!res);
        CHECK(invoke(&r,177,(uint32_t[]){0x83feb000,4,4},3,&res)&&!res);
        CHECK(xr_guest_load(&mem,XR_NV2A_BASE,4,&v)&&v==0x02a000a3);CHECK(xr_guest_load(&mem,XR_NV2A_BASE+0x1800,4,&v)&&v==0x02a010de);
        CHECK(xr_guest_store(&mem,XR_NV2A_BASE+0x2140,4,0x123));CHECK(xr_guest_load(&mem,XR_NV2A_BASE+0x2140,4,&v)&&v==0x123);
        CHECK(xr_guest_load(&mem,XR_NV2A_BASE+1,1,&v)&&v==0);
        CHECK(xr_guest_load(&mem,0xfd680504,4,&v));
        CHECK(xr_guest_store(&mem,0xfd680504,4,0x11223344)&&xr_guest_load(&mem,0xfd680505,1,&v)&&v==0x33);
        CHECK(xr_guest_store(&mem,0xfd680505,1,0xaa)&&xr_guest_load(&mem,0xfd680504,4,&v)&&v==0x1122aa44);
        CHECK(nv2a_mmio_read(gpu,0x680505,1)==0xaa);nv2a_mmio_write(gpu,0x680505,0xaa,1);
        CHECK(xr_guest_store(&mem,0xfd680507,2,0xbeef)&&xr_guest_load(&mem,0xfd680507,2,&v)&&v==0xbeef);
        CHECK(xr_guest_load(&mem,0xfd680504,4,&v)&&v==0xef22aa44&&xr_guest_load(&mem,0xfd680508,1,&v)&&v==0xbe);
        CHECK(xr_guest_store(&mem,0xfd6805f0,4,0x12345678)&&xr_guest_load(&mem,0xfd6805f1,2,&v)&&v==0x3456);
        CHECK(xr_guest_load(&mem,0xfd003214,1,&v)&&v==0x10&&xr_guest_load(&mem,0xfd003214,2,&v)&&v==0x10);
        CHECK(xr_guest_load(&mem,0xfd002400,1,&v)&&v==0x10);
        CHECK(xr_guest_load(&mem,0xfd003220,1,&v)&&!(v&0x10));
        CHECK(xr_guest_store(&mem,0xfd003228,4,0x00112233)&&xr_guest_store(&mem,0xfd003229,1,0x77)&&xr_guest_load(&mem,0xfd003228,4,&v)&&v==0x00117733);
        CHECK(xr_guest_store(&mem,0xfd003228,4,0));
        CHECK(xr_guest_load(&mem,0xfd009400,4,&v));uint64_t t0=v;xr_sleep_ns(2000000);
        CHECK(xr_guest_load(&mem,0xfd009400,4,&v)&&v!=t0&&xr_guest_load(&mem,0xfd009410,4,&v));
        CHECK(xr_guest_load(&mem,0xfd009401,1,&v)&&xr_guest_load(&mem,0xfd009402,2,&v));
        CHECK(xr_guest_load(&mem,0xfd10020c,4,&v)&&v==XR_RAM_BYTES&&xr_guest_load(&mem,0xfd400700,4,&v)&&v==0);
        CHECK(xr_guest_load(&mem,0xfd400720,4,&v)&&v==1);
        CHECK(xr_guest_store(&mem,0xfd100200,4,3)&&xr_guest_load(&mem,0xfd100200,1,&v)&&v==3);
        CHECK(xr_guest_store(&mem,0xfd100410,4,0xaabbccdd)&&xr_guest_load(&mem,0xfd100410,4,&v)&&v==0xaabaccdd);
        CHECK(xr_guest_store(&mem,0xfd100412,1,0x57)&&xr_guest_load(&mem,0xfd100410,4,&v)&&v==0xaa56ccdd);
        CHECK(xr_guest_store(&mem,0xfd100411,2,0x13ef)&&xr_guest_load(&mem,0xfd100410,4,&v)&&v==0xaa12efdd);
        nv2a_mmio_write(gpu,0x100410,0x10000,4);CHECK(nv2a_mmio_read(gpu,0x100410,4)==0);
        /* Seed sources under test; CPU writes may acknowledge, never raise. */
        gpu->pgraph.pending_interrupts=0x101;
        CHECK(xr_guest_store(&mem,0xfd000140,4,1)&&xr_guest_store(&mem,0xfd400140,4,0));
        CHECK(xr_guest_load(&mem,0xfd000100,4,&v)&&(v&0x1000)&&!gpu->irq_asserted);
        CHECK(xr_guest_store(&mem,0xfd400140,4,0x100)&&gpu->irq_asserted);
        CHECK(xr_guest_store(&mem,0xfd400100,1,1)&&xr_guest_load(&mem,0xfd400100,4,&v)&&v==0x100);
        CHECK(xr_guest_load(&mem,0xfd000100,4,&v)&&(v&0x1000));
        CHECK(xr_guest_store(&mem,0xfd400100,2,0x100)&&xr_guest_load(&mem,0xfd400100,4,&v)&&v==0);
        CHECK(xr_guest_load(&mem,0xfd000100,4,&v)&&!(v&0x1000)&&!gpu->irq_asserted);
        CHECK(xr_guest_store(&mem,0xfd400140,4,0));
        gpu->pmc.pending_interrupts|=0x3u;
        CHECK(xr_guest_store(&mem,0xfd000100,1,1)&&xr_guest_load(&mem,0xfd000100,4,&v)&&(v&3)==2);
        CHECK(xr_guest_store(&mem,0xfd000100,4,2)&&xr_guest_load(&mem,0xfd000100,4,&v)&&!(v&3));
        /* Model a DMA flip waiting for the presenter while holding PFIFO.
         * The presenter must be able to proceed before DMA unlocks. */
        TickJob tick={.gpu=gpu};
        OSInitEvent(&tick.done,false,OS_EVENT_MODE_MANUAL);
        qemu_mutex_lock(&gpu->pfifo.lock);
        XrThread *display=xr_thread_start(try_display_tick,&tick,65536,16);
        bool progressed=display&&OSWaitEventWithTimeout(&tick.done,OSMillisecondsToTicks(500));
        qemu_mutex_unlock(&gpu->pfifo.lock);
        CHECK(progressed);
        if(display)CHECK(xr_thread_join(&display,NULL)&&!tick.updated);
        /* Isolate the clock phase from preceding checks (no worker on GPU).
         * The first period is generated by a PMC read, not an IRQ enable. */
        gpu->clock_start_ns=xr_monotonic_ns();gpu->last_vblank_frame=0;
        CHECK(xr_guest_store(&mem,0xfd600140,4,0));
        CHECK(xr_guest_store(&mem,0xfd600100,1,1)&&xr_guest_load(&mem,0xfd600100,4,&v)&&!(v&1));
        CHECK(xr_guest_load(&mem,0xfd000100,4,&v)&&!(v&0x01000000));
        CHECK(xr_guest_store(&mem,0xfd400140,4,0x1234)&&xr_guest_load(&mem,0xfd400141,1,&v)&&v==0x12);
        CHECK(xr_guest_load(&mem,0xfd600808,4,&v)&&v<525);xr_sleep_ns(20000000);
        CHECK(!gpu->pcrtc.pending_interrupts);
        CHECK(xr_guest_load(&mem,alias+0x100,4,&v)&&(v&0x01000000)&&!gpu->irq_asserted);
        if(report)fprintf(report,"vblank_pmc_pending=%08x\n",(uint32_t)v);
        CHECK(xr_guest_load(&mem,0xfd600100,4,&v)&&(v&1));
        CHECK(xr_guest_store(&mem,0xfd600140,4,1)&&gpu->irq_asserted);
        CHECK(xr_guest_store(&mem,0xfd000140,4,0)&&!gpu->irq_asserted);
        CHECK(xr_guest_load(&mem,0xfd000100,4,&v)&&(v&0x01000000));
        CHECK(xr_guest_store(&mem,0xfd000140,4,1)&&gpu->irq_asserted);
        CHECK(xr_guest_store(&mem,0xfd600140,4,0)&&!gpu->irq_asserted);
        CHECK(xr_guest_store(&mem,0xfd000100,4,0x01000000)&&xr_guest_load(&mem,0xfd000100,4,&v)&&(v&0x01000000));
        CHECK(xr_guest_store(&mem,0xfd600101,1,0xff)&&xr_guest_load(&mem,0xfd600100,4,&v)&&(v&1));
        /* Re-anchor the phase in the already latched frame to keep the
         * W1C/no-immediate-relatch assertion away from a frame boundary. */
        gpu->clock_start_ns=xr_monotonic_ns()-UINT64_C(20000000);gpu->last_vblank_frame=1;
        CHECK(xr_guest_store(&mem,0xfd600100,4,1)&&xr_guest_load(&mem,0xfd600100,4,&v)&&!(v&1));
        CHECK(xr_guest_load(&mem,0xfd000100,4,&v)&&!(v&0x01000000));
        if(report)fprintf(report,"vblank_pmc_ack=%08x\n",(uint32_t)v);
        CHECK(!xr_nv2a_try_tick(NULL));CHECK(xr_nv2a_try_tick(gpu));CHECK(!(gpu->pcrtc.pending_interrupts&1)&&!(gpu->pmc.pending_interrupts&0x01000000));
        xr_sleep_ns(20000000);xr_nv2a_tick(gpu);
        CHECK((gpu->pcrtc.pending_interrupts&1)&&(gpu->pmc.pending_interrupts&0x01000000)&&!gpu->irq_asserted);
        CHECK(xr_guest_load(&mem,0xfd000100,4,&v)&&(v&0x01000000));
        if(report)fprintf(report,"vblank_pmc_next=%08x\n",(uint32_t)v);
        CHECK(xr_guest_store(&mem,0xfd000140,4,0)&&!gpu->irq_asserted);
        CHECK(xr_guest_store(&mem,0xfd600100,4,1));xr_sleep_ns(20000000);
        CHECK(xr_guest_load(&mem,0xfd600100,4,&v)&&(v&1)); /* PCRTC read alone refreshes */
        CHECK(xr_guest_load(&mem,0xfd000100,4,&v)&&(v&0x01000000));
        CHECK(xr_guest_store(&mem,0xfdf00001,4,0x11223344)&&xr_guest_load(&mem,0xfdf00001,4,&v)&&v==0x11223344);
        CHECK(xr_guest_store(&mem,0xfdffffff,1,0x77)&&xr_guest_load(&mem,0xfdffffff,1,&v)&&v==0x77&&!xr_guest_load(&mem,0xfdffffff,2,&v));
        xr_nv2a_set_method_sink(gpu,method,&methods);uint32_t words=0;
        CHECK(xr_guest_store(&mem,0x4000,4,(2u<<18)|(2u<<13)|0x200));CHECK(xr_guest_store(&mem,0x4004,4,0x12345678));CHECK(xr_guest_store(&mem,0x4008,4,0xaabbccdd));
        CHECK(xr_nv2a_walk(gpu,&mem,0x4000,0x4100,0x4000,0x400c,16,&words)==XR_PB_DONE&&words==3&&methods==2&&last_method==0x204&&last_param==0xaabbccdd);
        CHECK(xr_guest_store(&mem,0x4000,4,0x4001));CHECK(xr_nv2a_walk(gpu,&mem,0x4000,0x4100,0x4000,0x400c,8,&words)==XR_PB_LIMIT&&words==8);
        CHECK(xr_guest_store(&mem,0x4000,4,0x4201));CHECK(xr_nv2a_walk(gpu,&mem,0x4000,0x4100,0x4000,0x400c,8,&words)==XR_PB_BAD_ADDRESS);
        CHECK(xr_guest_store(&mem,0x4000,4,(1u<<18)|(2u<<13)|0x100));CHECK(xr_nv2a_walk(gpu,&mem,0x4000,0x4100,0x4000,0x4008,8,&words)==XR_PB_SINK_REJECTED);
        CHECK(xr_pb_init(&mem,gpu));xr_nv2a_set_guest_pages(gpu,pages);
        /* First USER doorbell is a physical end pointer, no FIFO setup. */
        char tracepath[512];snprintf(tracepath,sizeof tracepath,"%s/xr-nv2a-doorbell.log",root);
        FILE *trace=fopen(tracepath,"w");CHECK(trace&&xr_telemetry_begin(trace));
        uint32_t dma=0;CHECK(xr_pages_alloc(pages,0,4096,4096,true,&dma,NULL));
        uint32_t phys=dma&0x0fffffffu,lo=0,hi=0;
        CHECK(xr_pages_dma_acquire(pages,phys,&lo,&hi)&&lo==phys&&hi==phys+4096&&!xr_pages_free(pages,dma,true));
        xr_pages_dma_release(pages,lo,hi);
        CHECK(xr_guest_store(&mem,phys,4,(1u<<18)|0x200)&&xr_guest_store(&mem,phys+4,4,640u<<16));
        CHECK(xr_guest_store(&mem,0xfd100410,4,0x10000)&&xr_guest_load(&mem,0xfd100410,4,&v)&&!v);
        xbox_SpinWait(0x11000);
        CHECK(xr_guest_store(&mem,alias+0x800040,4,phys+8)&&xr_guest_load(&mem,alias+0x800044,4,&v)&&v==phys+8&&!xr_pb_faulted());
        CHECK(xr_guest_load(&mem,0xfd003240,4,&v)&&v==phys+8&&xr_guest_load(&mem,0xfd003244,4,&v)&&v==phys+8);
        /* BlockUntilIdle polls two low-water marks and the DMA push
         * state. A guest write to STATE cannot make an idle FIFO busy. */
        CHECK(xr_guest_store(&mem,0xfd003220,4,0x11));
        CHECK(xr_guest_load(&mem,0xfd003214,1,&v)&&v==0x10);
        CHECK(xr_guest_load(&mem,0xfd002400,1,&v)&&v==0x10);
        CHECK(xr_guest_load(&mem,0xfd003220,1,&v)&&v==1);
        CHECK(xr_guest_load(&mem,0xfd003220,4,&v)&&v==1);
        CHECK(xr_guest_store(&mem,0xfd003220,1,0x10)&&xr_guest_load(&mem,0xfd003220,4,&v)&&v==0);
        CHECK(xr_guest_store(&mem,0xfd003220,1,0x11)&&xr_guest_load(&mem,0xfd003220,4,&v)&&v==1);
        CHECK(xr_guest_store(&mem,0xfd003214,4,0)&&xr_guest_store(&mem,0xfd002400,4,0));
        CHECK(xr_guest_load(&mem,0xfd003214,4,&v)&&v==0x10);
        CHECK(xr_guest_load(&mem,0xfd002400,4,&v)&&v==0x10);
        /* Explicitly disabled PUSH0 must block, then resume when enabled. */
        CHECK(xr_guest_store(&mem,phys+8,4,(1u<<18)|0x204)&&xr_guest_store(&mem,phys+12,4,480u<<16));
        CHECK(xr_guest_store(&mem,0xfd003200,4,0)&&xr_guest_store(&mem,0xfd800040,4,phys+16)&&xr_guest_load(&mem,0xfd800044,4,&v)&&v==phys+8);
        CHECK(xr_guest_load(&mem,0xfd003214,1,&v)&&!(v&0x10));
        CHECK(xr_guest_load(&mem,0xfd002400,1,&v)&&!(v&0x10));
        CHECK(xr_guest_load(&mem,0xfd003220,1,&v)&&v==0x11);
        CHECK(xr_guest_store(&mem,0xfd003200,4,1)&&xr_guest_load(&mem,0xfd800044,4,&v)&&v==phys+16);
        uint64_t idle_cache=0,idle_runout=0,idle_push=0;
        CHECK(xr_guest_load(&mem,0xfd003214,1,&idle_cache)&&idle_cache==0x10);
        CHECK(xr_guest_load(&mem,0xfd002400,1,&idle_runout)&&idle_runout==0x10);
        CHECK(xr_guest_load(&mem,0xfd003220,1,&idle_push)&&idle_push==1);
        if(report)fprintf(report,"pfifo_idle_cache1=%08x pfifo_idle_runout=%08x pfifo_idle_dma_push=%08x\n",(uint32_t)idle_cache,(uint32_t)idle_runout,(uint32_t)idle_push);
        /* Identity linear descriptor and absolute branch in the same allocation. */
        CHECK(xr_guest_store(&mem,0xfd700000,4,2)&&xr_guest_store(&mem,0xfd700004,4,XR_RAM_BYTES-1)&&xr_guest_store(&mem,0xfd700008,4,0));
        CHECK(xr_guest_store(&mem,phys+16,4,(phys+24)|1)&&xr_guest_store(&mem,phys+24,4,(1u<<18)|0x208)&&xr_guest_store(&mem,phys+28,4,0x20));
        CHECK(xr_guest_store(&mem,0xfd800040,4,phys+32)&&xr_guest_load(&mem,0xfd800044,4,&v)&&v==phys+32);
        CHECK(xr_guest_store(&mem,0xfd700000,4,0)&&xr_guest_store(&mem,0xfd700004,4,0));
        /* Inactive channel never submits; invalid RAM range never advances GET. */
        CHECK(xr_guest_store(&mem,0xfd810040,4,phys+40)&&xr_guest_load(&mem,0xfd800044,4,&v)&&v==phys+32);
        CHECK(xr_guest_store(&mem,0xfd800040,4,phys+4096+4)&&xr_guest_load(&mem,0xfd800044,4,&v)&&v==phys+32);
        CHECK(xr_guest_load(&mem,0xfd003228,4,&v)&&(v&0xe0000000u)&&!xr_pb_faulted());
        CHECK(xr_guest_store(&mem,0xfd003228,4,0)&&xr_guest_store(&mem,0xfd002100,4,0xffffffff));
        CHECK(xr_guest_store(&mem,0xfd003244,4,0)&&xr_pages_free(pages,dma,true));
        /* Unowned PUT cannot be interpreted as the beginning of a PB. */
        CHECK(xr_guest_store(&mem,0xfd800040,4,phys+8)&&xr_guest_load(&mem,0xfd800044,4,&v)&&v==0);
        CHECK(xr_guest_load(&mem,0xfd003228,4,&v)&&(v&0xe0000000u));
        CHECK(xr_guest_store(&mem,0xfd003228,4,0)&&xr_guest_store(&mem,0xfd002100,4,0xffffffff)&&xr_guest_store(&mem,0xfd003240,4,0));
        /* A genuine unknown method latches fault and is not acknowledged. */
        CHECK(xr_pages_alloc(pages,0,4096,4096,true,&dma,NULL));phys=dma&0x0fffffffu;
        CHECK(xr_guest_store(&mem,phys,4,(1u<<18)|0x1ffc)&&xr_guest_store(&mem,phys+4,4,0x12345678));
        CHECK(xr_guest_store(&mem,0xfd800040,4,phys+8)&&xr_guest_load(&mem,0xfd800044,4,&v)&&v==0&&xr_pb_faulted());
        CHECK(xr_guest_store(&mem,0xfd003228,4,0)&&xr_guest_store(&mem,0xfd002100,4,0xffffffff)&&xr_guest_store(&mem,0xfd003240,4,0)&&xr_pages_free(pages,dma,true));
        xr_pb_shutdown();CHECK(xr_pb_init(&mem,gpu));
        if(trace){xr_telemetry_heartbeat(0,0,0,false,true);xr_telemetry_end();fclose(trace);}
        trace=fopen(tracepath,"r");CHECK(trace!=NULL);
        if(trace){char line[2048];bool submitted=false,done=false,blocked=false,invalid=false,wbc=false,spin=false,counts=false;
            while(fgets(line,sizeof line,trace)){
                submitted|=strstr(line,"telemetry=nv2a_doorbell")&&strstr(line,"status=submit");
                done|=strstr(line,"telemetry=nv2a_doorbell")&&strstr(line,"status=done mode=physical");
                blocked|=strstr(line,"telemetry=nv2a_doorbell")&&strstr(line,"status=blocked");
                invalid|=strstr(line,"telemetry=nv2a_doorbell")&&strstr(line,"status=bad_address");
                wbc|=strstr(line,"telemetry=nv2a_pfb_wbc val=00010000")!=NULL;
                spin|=strstr(line,"telemetry=spin_wait va=00011000")!=NULL;
                counts|=strstr(line,"pb_accepted=3 pb_rejected=3")&&strstr(line,"nv2a_accepted=3 nv2a_rejected=1")&&strstr(line,"nv2a_first_unsupported=1ffc");
            }fclose(trace);CHECK(submitted&&done&&blocked&&invalid&&wbc&&spin&&counts);}
        /* PRAMIN instance 0x11c, inclusive wide limit, physical alias.
         * First PUT is exactly the allocated base: no word may be consumed. */
        snprintf(tracepath,sizeof tracepath,"%s/xr-nv2a-pramin.log",root);
        trace=fopen(tracepath,"w");CHECK(trace&&xr_telemetry_begin(trace));
        CHECK(xr_pages_alloc(pages,0,4096,4096,true,&dma,NULL));phys=dma&0x0fffffffu;
        CHECK(xr_guest_store(&mem,0xfd7011c0,4,2)&&xr_guest_store(&mem,0xfd7011c4,4,0xffffffffu)&&
              xr_guest_store(&mem,0xfd7011c8,4,dma)&&xr_guest_store(&mem,0xfd7011cc,4,0x13579bdf));
        CHECK(xr_guest_load(&mem,0xfd7011c0,4,&v)&&v==2&&xr_guest_load(&mem,0xfd7011c4,4,&v)&&v==0xffffffffu);
        CHECK(xr_guest_load(&mem,0xfd7011c8,4,&v)&&v==dma&&xr_guest_load(&mem,0xfd7011cc,4,&v)&&v==0x13579bdf);
        CHECK(xr_guest_load(&mem,0xfd7011cd,1,&v)&&v==0x9b);
        DMAObject desc=nv_dma_load(gpu,0x11c0);
        CHECK(desc.dma_class==2&&desc.dma_target==0&&desc.address==phys&&desc.limit==0xffffffffu);
        CHECK(xr_guest_store(&mem,0xfd00322c,4,0x11c)&&xr_guest_store(&mem,0xfd003244,4,0));
        CHECK(xr_guest_store(&mem,0xfd003200,4,1)&&xr_guest_store(&mem,0xfd003204,4,0x100)&&xr_guest_store(&mem,0xfd003220,4,1)&&xr_guest_store(&mem,0xfd003250,4,1));
        /* Poison the first word to detect accidental walk on empty sync. */
        CHECK(xr_guest_store(&mem,phys,4,0xffffffffu));
        CHECK(xr_guest_store(&mem,0xfd800040,4,phys)&&xr_guest_load(&mem,0xfd800044,4,&v)&&v==phys&&!xr_pb_faulted());
        CHECK(xr_guest_load(&mem,0xfd003240,4,&v)&&v==phys&&xr_guest_load(&mem,0xfd003244,4,&v)&&v==phys);
        CHECK(xr_guest_store(&mem,phys,4,(1u<<18)|0x200)&&xr_guest_store(&mem,phys+4,4,640u<<16));
        CHECK(xr_guest_store(&mem,0xfd800040,4,phys+8)&&xr_guest_load(&mem,0xfd800044,4,&v)&&v==phys+8&&!xr_pb_faulted());
        /* Reuse each source span as soon as PUT returns. A worker that
         * retains a RAM pointer instead of a snapshot sees the poison.
         * Mix back-to-back PUTs with repeated GET drains on both slots. */
        bool started=xr_nv2a_worker_start(gpu);
        CHECK(started);
        if(started){
            enum { BATCHES=32, BATCH_WORDS=24, BATCH_BYTES=BATCH_WORDS*4 };
            uint8_t poison[BATCH_BYTES];
            memset(poison,0xff,sizeof poison);
            uint32_t cursor=phys+8,width=0;
            for(unsigned i=0;i<BATCHES;i++){
                /* Every other pair of PUTs jumps over a poison word. CPU1 must
                 * complete the branch before releasing the linear tail. */
                unsigned prefix=(i&2)?2:0;
                bool written=!prefix||(xr_guest_store(&mem,cursor,4,(cursor+8)|1)&&
                    xr_guest_store(&mem,cursor+4,4,0xffffffffu));
                written=written&&xr_guest_store(&mem,cursor+4*prefix,4,
                    0x40000000u|((BATCH_WORDS-1u-prefix)<<18)|0x200u);
                for(unsigned j=1+prefix;j<BATCH_WORDS;j++)
                    written=written&&xr_guest_store(&mem,cursor+j*4,4,(320u+i*BATCH_WORDS+j)<<16);
                CHECK(written&&xr_guest_store(&mem,0xfd800040,4,cursor+BATCH_BYTES));
                CHECK(xr_memory_write(&mem,cursor,poison,sizeof poison));
                CHECK(xr_guest_store(&mem,0xfd100410,4,0x10000)&&
                      xr_guest_load(&mem,0xfd100410,4,&v)&&v==0);
                cursor+=BATCH_BYTES;
                if(i%7==4){
                    CHECK(xr_guest_load(&mem,0xfd800044,4,&v)&&v==cursor);
                    xr_nv2a_worker_drain(gpu);
                    CHECK(xr_guest_load(&mem,0xfd800044,4,&v)&&v==cursor);
                    CHECK(xr_pb_method_state(0,0x200,&width)&&
                          width==((320u+(i+1)*BATCH_WORDS-1u)<<16));
                }
            }
            CHECK(xr_guest_load(&mem,0xfd800044,4,&v)&&v==phys+8+BATCHES*BATCH_BYTES);
            /* A branch cannot be rebased into the linear copy. Jump over
             * poison and execute the last register write synchronously. */
            CHECK(xr_guest_store(&mem,cursor,4,(cursor+88)|1u));
            CHECK(xr_guest_store(&mem,cursor+4,4,0xffffffffu));
            CHECK(xr_guest_store(&mem,cursor+88,4,(1u<<18)|0x204));
            CHECK(xr_guest_store(&mem,cursor+92,4,480u<<16));
            cursor+=96;
            CHECK(xr_guest_store(&mem,0xfd800040,4,cursor));
            XrNvWorkerStats st=xr_nv2a_worker_stop(gpu);
            uint32_t height=0;
            CHECK(xr_pb_method_state(0,0x204,&height)&&height==(480u<<16));
            if(report)fprintf(report,"dma_worker submitted=%u snapshots=%u core=%u slots=%x\n",
                              st.submitted,st.snapshots,st.core,st.slots);
            CHECK(st.submitted==BATCHES+1&&st.snapshots==BATCHES);
            CHECK(st.core==1&&st.slots==3);
            CHECK(st.ahead>0&&st.ahead<=BATCHES/2);
            CHECK(!xr_pb_faulted()&&xr_pb_method_state(0,0x200,&width)&&
                  width==((320u+BATCHES*BATCH_WORDS-1u)<<16));
            CHECK(xr_guest_load(&mem,0xfd003244,4,&v)&&v==cursor);
            /* One Espresso cache line per PUT, alternating both slots.
             * Overwrite immediately to catch any post-ack guest reads. */
            bool small=xr_nv2a_worker_start(gpu);
            CHECK(small);
            if(small){
                for(unsigned k=0;k<8;k++){
                    CHECK(xr_guest_store(&mem,cursor,4,0x401c0200u));
                    for(unsigned m=1;m<8;m++)
                        CHECK(xr_guest_store(&mem,cursor+4*m,4,(640u+k)<<16));
                    CHECK(xr_guest_store(&mem,0xfd800040,4,cursor+32));
                    CHECK(xr_memory_write(&mem,cursor,poison,32));
                    cursor+=32;
                }
                xr_nv2a_worker_drain(gpu);
                XrNvWorkerStats line=xr_nv2a_worker_stop(gpu);
                CHECK(line.snapshots==8&&line.slots==3&&line.ahead>0);
                CHECK(xr_pb_method_state(0,0x200,&width)&&width==(647u<<16));
                CHECK(xr_guest_load(&mem,0xfd003244,4,&v)&&v==cursor);
            }
        }
        /* A non-RAM target is rejected even with an exact allocation base. */
        CHECK(xr_guest_store(&mem,0xfd7011c0,4,0x00030002)&&xr_guest_store(&mem,0xfd003244,4,0));
        CHECK(xr_guest_store(&mem,0xfd800040,4,phys)&&xr_guest_load(&mem,0xfd800044,4,&v)&&v==0&&!xr_pb_faulted());
        CHECK(xr_guest_load(&mem,0xfd003228,4,&v)&&(v&0xe0000000u));
        CHECK(xr_guest_store(&mem,0xfd003228,4,0)&&xr_guest_store(&mem,0xfd002100,4,0xffffffff)&&
              xr_guest_store(&mem,0xfd003240,4,0)&&xr_pages_free(pages,dma,true));
        if(trace){xr_telemetry_heartbeat(0,0,0,false,true);xr_telemetry_end();fclose(trace);}
        trace=fopen(tracepath,"r");CHECK(trace!=NULL);
        if(trace){char line[2048];bool empty=false,detail=false,counts=false;
            while(fgets(line,sizeof line,trace)){
                empty|=strstr(line,"status=done mode=physical")&&strstr(line,"instance=0000011c words=0");
                detail|=strstr(line,"mode=object instance=0000011c inst_w0=00030002 inst_w1=ffffffff")&&strstr(line,"inst_w2=")&&strstr(line,"inst_w3=13579bdf inst_valid=1");
                /* 34 original PUTs plus eight single-line PUTs.
                 * 706 original methods plus eight groups of seven. */
                counts|=strstr(line,"pb_accepted=42 pb_rejected=1")&&strstr(line,"nv2a_accepted=762 nv2a_rejected=0");
            }fclose(trace);CHECK(empty&&detail&&counts);}
        /* Linear DMA object at PRAMIN+0x100. Object-relative jump to +8. */
        CHECK(xr_guest_store(&mem,0xfd700100,4,2)&&xr_guest_store(&mem,0xfd700104,4,0xff)&&xr_guest_store(&mem,0xfd700108,4,0x4000));
        CHECK(xr_guest_store(&mem,0x4000,4,9)&&xr_guest_store(&mem,0x4008,4,(1u<<18)|0x200)&&xr_guest_store(&mem,0x400c,4,640u<<16));
        CHECK(xr_guest_store(&mem,0xfd00322c,4,0x10)&&xr_guest_store(&mem,0xfd003244,4,0));
        CHECK(xr_guest_store(&mem,0xfd003200,4,1)&&xr_guest_store(&mem,0xfd003204,4,0x100)&&xr_guest_store(&mem,0xfd003220,4,1)&&xr_guest_store(&mem,0xfd003250,4,1));
        CHECK(xr_guest_store(&mem,alias+0x800040,4,16)&&xr_guest_load(&mem,alias+0x800044,4,&v)&&v==16&&!xr_pb_faulted());
        CHECK(xr_guest_load(&mem,0xfd003244,4,&v)&&v==16);
        /* Large valid object submission: 65536 padding words followed by a
         * real Kelvin method. The old 65536-word DMA limit rejected it. */
        uint32_t big=0;
        CHECK(xr_pages_alloc(pages,0,0x80000,4096,true,&big,NULL));
        uint32_t big_phys=big&0x0fffffffu;
        uint8_t *pad=calloc(1,0x40000);CHECK(pad!=NULL);
        if(pad){CHECK(xr_memory_write(&mem,big_phys,pad,0x40000));free(pad);}
        CHECK(xr_guest_store(&mem,big_phys+0x40000,4,(1u<<18)|0x200)&&xr_guest_store(&mem,big_phys+0x40004,4,320u<<16));
        CHECK(xr_guest_store(&mem,0xfd700104,4,0x7ffff)&&xr_guest_store(&mem,0xfd700108,4,big_phys)&&xr_guest_store(&mem,0xfd003244,4,0));
        CHECK(xr_guest_store(&mem,0xfd800040,4,0x40008)&&xr_guest_load(&mem,0xfd800044,4,&v)&&v==0x40008&&!xr_pb_faulted());
        uint32_t method_value=0;CHECK(xr_pb_method_state(0,0x200,&method_value)&&method_value==(320u<<16));
        CHECK(xr_guest_store(&mem,0xfd700104,4,0xff)&&xr_guest_store(&mem,0xfd700108,4,0x4000)&&xr_guest_store(&mem,0xfd003244,4,16)&&xr_pages_free(pages,big,true));
        CHECK(xr_guest_store(&mem,0xfd800040,4,0x104)&&xr_guest_load(&mem,0xfd800044,4,&v)&&v==16);
        CHECK(xr_guest_load(&mem,0xfd003228,4,&v)&&(v&0xe0000000));
        CHECK(xr_guest_load(&mem,0xfd002100,4,&v)&&(v&0x1000));
        CHECK(xr_guest_store(&mem,0xfd002140,4,0x1000)&&xr_guest_load(&mem,0xfd000100,4,&v)&&(v&0x100));
        /* PMC's aggregate bit reasserts while the source remains pending. */
        CHECK(xr_guest_store(&mem,0xfd000101,1,1)&&xr_guest_load(&mem,0xfd000100,4,&v)&&(v&0x100));
        CHECK(xr_guest_store(&mem,0xfd002100,1,0xff)&&xr_guest_load(&mem,0xfd002100,4,&v)&&(v&0x1000));
        CHECK(xr_guest_store(&mem,0xfd002101,1,0x10)&&xr_guest_load(&mem,0xfd002100,4,&v)&&!(v&0x1000));
        CHECK(xr_guest_load(&mem,0xfd000100,4,&v)&&!(v&0x100));
        CHECK(invoke(&r,183,(uint32_t[]){alias,0x1000000},2,&res)&&res==0);
        CHECK(!xr_guest_load(&mem,alias,4,&v)&&!xr_guest_store(&mem,alias+0x800040,4,0)&&xr_guest_load(&mem,XR_NV2A_BASE,4,&v)&&v==0x02a000a3);
        xr_pb_shutdown();xr_memory_bind(&mem,(XrMmioDevice){0},(XrMmioDevice){0});xr_nv2a_destroy(gpu);
    }
    object_setup_test(&mem,pages,root);
    test_vsh_cache();
    class_copy_test(&mem,pages,root);
    uint8_t sample[]={0x34,0x12,0x00,0x80};CHECK(xr_apu_dma_write(&mem,0x80005001,sample,sizeof sample));
    CHECK(xr_apu_submit_pcm(&mem,0x5001,1,pcm)&&samples==1&&left==0x1234&&right==-32768);
    CHECK(!xr_apu_dma_write(&mem,XR_APU_BASE,sample,4));CHECK(!xr_apu_dma_read(&mem,XR_RAM_BYTES-1,sample,4));
    {
        const uint8_t y[]={16,235,81,81,0,235,16,81,81},u[]={128,90},v[]={128,240};
        uint8_t out[36]={0};
        xr_yuv420_argb(y,u,v,4,2,5,2,out,20);
        CHECK(out[0]==0&&out[3]==255&&out[4]==254&&out[20]==254&&out[24]==0);
        CHECK(out[8]==0&&out[9]==0&&out[10]==254&&out[11]==255&&out[16]==0);
    }
    float bins[32][32]={{0}};CHECK(xr_apu_submit_bins(&bins[0][0],32,32,pcm)&&samples==33&&left==0&&right==0);
    hal_xr_audio_prepare();bool audio=xa2_init()!=0;CHECK(audio);if(audio){for(unsigned i=0;i<16;i++)CHECK(xr_apu_submit_bins(&bins[0][0],32,32,xa2_submit_samples));
        CHECK(xa2_queued_samples()>0);xa2_expect_drain();for(unsigned i=0;i<30;i++){hal_xr_audio_pump();xr_sleep_ns(2000000);}CHECK(xa2_samples_played()>0);xa2_shutdown();}
finish:
    xr_pages_destroy(pages);xr_nt_destroy(nt);xr_memory_shutdown(&mem);if(report){fprintf(report,"checks=%u\nfail=%u\n",checks,fail);fclose(report);}WHBUnmountSdCard();WHBProcShutdown();return fail?1:0;
}
