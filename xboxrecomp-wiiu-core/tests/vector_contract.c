#include "recomp_types.h"
#include "xr_mmx_pack.h"
#include "xr_game_hle.h"
#include <whb/proc.h>
#include <whb/sdcard.h>
static FILE *report;static unsigned checks,fail;
#define CHECK(x) do{checks++;if(!(x)){fail++;if(report)fprintf(report,"FAIL %d: %s\n",__LINE__,#x);}}while(0)
typedef struct {XrGuestThread *thread;XrImports *imports;} Work;
static int increment(void *p){
    Work *w=p;CPUContext c={0};if(!xr_recomp_attach(&c,w->thread,w->imports,NULL))return 0;
    for(unsigned i=0;i<1000;i++)(void)RECOMP_ATOMIC_ADD32(XBOX_PTR(0x2000),1);
    return xr_recomp_detach(&c);
}
static __attribute__((noinline)) void test_page_rights(XrMemory *m){
    {
        uint8_t rights[2]={0};
        XrMemory local={.ram=m->ram,.page_protect=rights};
        CPUContext candidate={.scalar_ram=m->ram,.scalar_rights=rights};
        bool valid=true;
        for(unsigned k=0;k<256;k++){
            rights[1]=(uint8_t)k;
            unsigned mask=xr_ram_protection_rights(k);
            bool plain=k==0||k==4;
            valid&=(xr_recomp_plain_ptr(&candidate,0x1000,4)!=NULL)==plain;
            valid&=(xr_recomp_plain_ptr(&candidate,0x80001000,4)!=NULL)==plain;
            valid&=(xr_ram_scalar_ptr(&local,0x1000,4,XR_ACCESS_READ)!=NULL)==!!(mask&XR_ACCESS_READ);
            valid&=(xr_ram_scalar_ptr(&local,0x80001000,4,XR_ACCESS_WRITE)!=NULL)==!!(mask&XR_ACCESS_WRITE);
            valid&=(xr_ram_scalar_ptr(&local,0xf0001000,4,XR_ACCESS_READ)!=NULL)==!!(mask&XR_ACCESS_READ);
        }
        CHECK(valid);
        rights[1]=4;
        CHECK(!xr_ram_scalar_ptr(&local,0x1ffe,4,XR_ACCESS_READ));
        CHECK(!xr_ram_scalar_ptr(&local,0xfd100410,4,XR_ACCESS_WRITE));
    }
}
static bool probe_read(void *opaque,uint32_t offset,unsigned width,uint64_t *v){
    if(offset!=0x100||width!=4)return false;
    *v=*(uint32_t *)opaque;
    return true;
}
static bool probe_write(void *opaque,uint32_t offset,unsigned width,uint64_t v){
    if(offset!=0x100||width!=4)return false;
    *(uint32_t *)opaque=(uint32_t)v;
    return true;
}
static void test_scalar_paths(CPUContext *c,XrMemory *m){
    CHECK(c->scalar_ram==m->ram&&c->scalar_rights==m->page_protect);
    CHECK(!xr_recomp_plain_ptr(c,0,4)&&!xr_recomp_plain_ptr(c,0x80000000,4));
    CHECK(!xr_recomp_plain_ptr(c,XR_KERNEL_DATA_BASE,1));
    CHECK(!xr_recomp_plain_ptr(c,0x3ffe,4)&&!xr_recomp_plain_ptr(c,0x3000,3));
    CHECK(!xr_recomp_plain_ptr(c,0x04003000,4)&&!xr_recomp_plain_ptr(c,0xf0003000,4));
    CHECK(xr_recomp_plain_ptr(c,0x80003000,4)==m->ram+0x3000);
    uint8_t saved[8];
    memcpy(saved,m->ram+0x3000,4);
    memcpy(saved+4,m->ram+0x3ffe,4);
    MEM_WRITE32(0x3000,0x87654321);
    CHECK(MEM_READ8(0x3000)==0x21&&MEM_READ16(0x80003002)==0x8765);
    MEM_WRITE16(0x80003000,0x1234);
    MEM_WRITE8(0x3003,0xfe);
    CHECK(MEM_READ32(0x3000)==0xfe651234);
    CHECK(MEM_READ32(0xf0003000)==0xfe651234&&MEM_READ32(0x04003000)==0xfe651234);
    MEM_WRITE32(0x3ffe,0x56789abc);
    CHECK(MEM_READ32(0x80003ffe)==0x56789abc&&MEM_READ16(0x4000)==0x5678);
    uint8_t *page=m->page_protect+3;
    uint8_t old=*page;
    __atomic_store_n(page,2,__ATOMIC_RELEASE);
    CHECK(!xr_recomp_plain_ptr(c,0x3000,4)&&MEM_READ32(0x3000)==0xfe651234);
    CHECK(!xr_guest_store(m,0x80003000,4,0));
    __atomic_store_n(page,old,__ATOMIC_RELEASE);
    CHECK(xr_recomp_plain_ptr(c,0x3000,4)&&MEM_READ32(0x3000)==0xfe651234);
    memcpy(m->ram+0x3000,saved,4);
    memcpy(m->ram+0x3ffe,saved+4,4);

    XrMmioDevice nv=m->nv2a,apu=m->apu;
    uint32_t video=0,sound=0;
    xr_memory_bind(m,(XrMmioDevice){&video,probe_read,probe_write},
                     (XrMmioDevice){&sound,probe_read,probe_write});
    MEM_WRITE32(XR_NV2A_BASE+0x100,0x12345678);
    MEM_WRITE32(XR_APU_BASE+0x100,0x87654321);
    CHECK(video==0x12345678&&MEM_READ32(XR_NV2A_BASE+0x100)==video);
    CHECK(sound==0x87654321&&MEM_READ32(XR_APU_BASE+0x100)==sound);
    xr_memory_bind(m,nv,apu);
    CHECK(!c->memory_fault);
}
static unsigned hle_result;
static void replacement(void){hle_result=17;}
static void translated(void){hle_result=1;}
static bool generated_bridge(XrGuestThread *thread,void *opaque){
    (void)thread;(void)opaque;translated();return true;
}
static bool duplicate_hooks(void){
    if(!xr_register_hle_hook(0x1201,replacement))return false;
    return xr_register_hle_hook(0x1201,replacement);
}
static bool bad_hooks(void){
    (void)xr_register_hle_hook(0x1201,NULL);
    (void)xr_register_hle_hook(0x1202,replacement);
    (void)xr_register_hle_hook(0xfe000004,replacement);
    return true;
}
static bool install_hooks(void){return xr_register_hle_hook(0x1201,replacement);}
static __attribute__((noipa)) void test_hooks(CPUContext *c){
    XrIcallTable *table=xr_icall_create(2);
    CHECK(table!=NULL);if(!table)return;
    CHECK(!xr_register_hle_hook(0x1201,replacement));
    CHECK(xr_icall_add(table,0x1201,generated_bridge,NULL));
    CHECK(xr_icall_add_manual(table,0x1203,translated));
    CHECK(!xr_icall_install_hle(table,duplicate_hooks));
    CHECK(!xr_icall_install_hle(table,bad_hooks));
    CHECK(xr_icall_install_hle(table,install_hooks));
    CHECK(!xr_lookup_hle_hook(table,0x1201));
    CHECK(xr_icall_seal(table));
    CHECK(!xr_icall_install_hle(table,install_hooks));
    CHECK(!xr_register_hle_hook(0x1203,replacement));
    CHECK(xr_lookup_hle_hook(table,0x1201)==replacement);
    CHECK(!xr_lookup_hle_hook(table,0x1202)&&!xr_lookup_hle_hook(table,0x1203));
    uint8_t *page=c->thread->memory->page_protect+1;
    uint8_t saved=*page;*page=0x40;
    hle_result=0;
    CHECK(xr_icall(table,c->imports,c->thread,0x1201)&&hle_result==17);
    CHECK(xr_icall(table,c->imports,c->thread,0x1203)&&hle_result==1);
    *page=4;
    CHECK(!xr_icall(table,c->imports,c->thread,0x1201)&&hle_result==1);
    *page=saved;
    xr_icall_destroy(table);
}
static void test(XrMemory *m,const char *root){
    XrGuestPages *pages=xr_pages_create(m,0x200000,0x200000);XrMounts mounts={root,root,root,root};XrNt *nt=xr_nt_create(&mounts);
    XrGuestThread t={0},worker={0};CPUContext c={0};XrImports imports={m,nt,pages};
    CHECK(pages&&nt);if(!pages||!nt)goto done;
    CHECK(xr_thread_guest_init(&t,m,pages,65536,0,0,0));CHECK(xr_thread_guest_init(&worker,m,pages,65536,0,0,0));
    bool attached=xr_recomp_attach(&c,&t,&imports,NULL);CHECK(attached);if(!attached)goto done;
    /* Faults need the exact per-thread VA even between heartbeat samples. */
    for(unsigned i=0;i<127;i++)xr_recomp_direct_target_ctx(&c,0x20000u+i*4u);
    CHECK(c.last_guest_va==0x201f8u&&c.pending_targets==127);
    xr_recomp_direct_target_ctx(&c,0x201fcu);
    CHECK(c.last_guest_va==0x201fcu&&!c.pending_targets);
    xr_recomp_direct_target_ctx(&c,0x20200u);
    CHECK(c.last_guest_va==0x20200u&&c.pending_targets==1);
    test_page_rights(m);
    test_hooks(&c);
    test_scalar_paths(&c,m);
    {
        static XrHotSite outer={.name="sub_00010001"},inner={.name="sub_00010002"};
        uint32_t time=0;
        XrHotCall a={&outer,&time,0xfffffff0u,0};
        XrHotCall b={&inner,&time,0xfffffff8u,0};
        xr_hot_finish(&b,8);
        xr_hot_finish(&a,24);
        CHECK(time==40&&inner.ticks==16&&outer.ticks==24);
        CHECK(inner.calls==1&&outer.calls==1);
        static char hot[512];
        xr_hot_report(hot,sizeof hot);
        CHECK(strstr(hot,"top10=sub_00010001:1:")&&strstr(hot,",sub_00010002:1:"));
        xr_hot_report(hot,sizeof hot);
        CHECK(!strstr(hot,"sub_00010001"));
    }
    g_xmm0=XMM_SCALAR_BITS(0x3f800000);CHECK(g_xmm0.f[0]==1&&g_xmm0.q[0]==0x3f800000&&g_xmm0.ub[3]==0x3f);
    g_xmm1=_mm_set_ps(4,3,2,1);__m128 a=_mm_add_ps(g_xmm1,_mm_set1_ps(2));CHECK(a.f[0]==3&&a.f[3]==6);
    a=_mm_mul_ps(a,g_xmm1);CHECK(a.f[0]==3&&a.f[1]==8&&a.f[2]==15&&a.f[3]==24);
    a=_mm_shuffle_ps(a,a,_MM_SHUFFLE(0,1,2,3));CHECK(a.f[0]==24&&a.f[3]==3);
    XMM_STORE(0x1001,a);__m128 b=XMM_MEM(0x1001);CHECK(b.f[0]==24&&b.f[3]==3&&MEM32(0x1001)==0x41c00000u);
    _mm_storeu_ps(XBOX_PTR_BYTES(0x1033,16),g_xmm1);b=_mm_loadu_ps(XBOX_PTR_BYTES(0x1033,16));CHECK(b.f[1]==2&&b.f[3]==4);
    CHECK(XMM_MOVEMASK(_mm_set_ps(-0.f,1,-1,0))==10);
    b=_mm_min_ps(_mm_set1_ps(NAN),_mm_set1_ps(-0.f));CHECK(b.u[0]==0x80000000u);
    b=XMM_CMP_PRED(_mm_set1_ps(NAN),a,3);CHECK(b.u[0]==UINT32_MAX&&b.u[3]==UINT32_MAX);
    __m128i i=_mm_add_epi32(_mm_set1_epi32(-1),_mm_set1_epi32(2));CHECK(i.u[0]==1&&i.u[3]==1);
    i=_mm_mullo_epi16(_mm_set1_epi32(-1),_mm_set1_epi32(-1));CHECK(i.uw[0]==1&&i.uw[7]==1);
    i=_mm_shuffle_epi32(_mm_set_epi32(4,3,2,1),0x1b);CHECK(i.u[0]==4&&i.u[3]==1);
    CHECK(_mm_slli_epi32(i,32).u[0]==0&&_mm_srli_epi32(i,1).u[0]==2);
    __m128d d=XMM_ZERO();d.d[0]=1.5;d.d[1]=-2;d=_mm_mul_pd(d,d);CHECK(d.d[0]==2.25&&d.d[1]==4);
    g_mm0=MMX_FROM32(0x12345678);CHECK(g_mm0.q==0x12345678&&g_mm0.ub[0]==0x78&&g_mm0.uw[1]==0x1234);
    g_mm1=MMX_MEM(0x1033);CHECK(g_mm1.q==UINT64_C(0x400000003f800000));
    RecompMmx k=MMX_ZERO();k.q=UINT64_C(0xffffffffffffffff);CHECK(MMX_PADDUSB(k,k).q==k.q&&MMX_PADDB(k,k).ub[0]==254);
    k=MMX_ZERO();for(unsigned j=0;j<4;j++)k.w[j]=-32768;CHECK(MMX_PMADDWD(k,k).ud[0]==0x80000000u);
    xr_xmm_store_ctx(&c,0x80001064u,g_xmm1);
    CHECK(MEM32(0x1064)==0x3f800000&&MEM32(0x1070)==0x40800000);
    CHECK(xr_mmx_load_ctx(&c,0xf0001064u).q==UINT64_C(0x400000003f800000));
    xr_mmx_store_ctx(&c,0x106c,g_mm0);
    CHECK(xr_xmm_load_ctx(&c,0x80001064u).q[1]==0x12345678);
    CHECK(xr_vector_span(&c,0x1ffc,8,XR_ACCESS_READ)==NULL);
    {
        RecompMmx low=MMX_FROM32(0x11223344),high=MMX_FROM32(0x55667788);
        RecompMmx saved_mm[8];memcpy(saved_mm,c.mm,64);
        for(unsigned j=0;j<2;j++){
            uint32_t start=j?0x1fe0:0x1600;
            uint8_t orig[64];
            for(unsigned i=0;i<64;i++)orig[i]=m->ram[start+i]=(uint8_t)(17*i+j);
            xr_mmx_copy64(&c,start+4,start);
            CHECK(!memcmp(orig,c.mm,64)&&!memcmp(orig,m->ram+start+4,64));
        }
        memcpy(c.mm,saved_mm,64);
        xr_mmx_store_pair(&c,0x1104,low,high);
        CHECK(MEM64(0x1104)==low.q&&MEM64(0x110c)==high.q);
        xr_mmx_store_pair(&c,0x1ff8,high,low);
        CHECK(MEM64(0x1ff8)==high.q&&MEM64(0x2000)==low.q);
        bool equal=true;
        for(unsigned k=0;k<256;k++){
            RecompMmx raw=MMX_FROM32(k*0x97d8e451u),fill=MMX_FROM32(k*0x201ef873u);
            RecompMmx bias,saved;bias.q=UINT64_C(0xffffffff80000001);
            RecompMmx u=MMX_PUNPCKLBW(raw,fill);
            RecompMmx w=MMX_PADDD(MMX_PUNPCKLWD(u,fill),bias);
            RecompXmm ref=XMM_FROM_PI(XMM_ZERO(),w),out;
            ref=XMM_SHUFFLE(ref,ref,0x50);
            xr_mmx_chroma(&raw,&saved,&out,fill,bias);
            equal&=u.q==saved.q&&raw.q==w.q&&!memcmp(&ref,&out,16);
        }
        CHECK(equal);
    }
    CHECK(xr_vector_span(&c,0x84001000u,8,XR_ACCESS_READ)==NULL);
    MMX_STORE(0x1051,g_mm0);CHECK(MEM64(0x1051)==g_mm0.q);
    CHECK(MMX_PSHUFW(g_mm0,0x55).uw[3]==0x1234);
    {
        static const struct {float value;int32_t nearest,truncated;} cases[]={
            {0.5f,0,0},{-0.5f,0,0},{1.5f,2,1},{-1.5f,-2,-1},{2.5f,2,2},{-2.5f,-2,-2},
            {3.8f,4,3},{-3.8f,-4,-3},{0x1.fffffep30f,2147483520,2147483520},
            {0x1p31f,INT32_MIN,INT32_MIN},{-0x1p31f,INT32_MIN,INT32_MIN},
            {NAN,INT32_MIN,INT32_MIN},{INFINITY,INT32_MIN,INT32_MIN},{-INFINITY,INT32_MIN,INT32_MIN}
        };
        for(unsigned j=0;j<sizeof cases/sizeof *cases;j++){
            volatile float value=cases[j].value;
            CHECK(MMX_CVT_F2I(value,0)==cases[j].nearest);
            CHECK(MMX_CVT_F2I(value,1)==cases[j].truncated);
        }
        RecompMmx pair=MMX_FROM_PS(-3.5f,4.5f,0);
        xr_mmx_store_ctx(&c,0x1104,pair);
        CHECK(MEM32(0x1104)==0xfffffffcu&&MEM32(0x1108)==4);
        CHECK(xr_mmx_load_ctx(&c,0x80001104).q==pair.q);
        xr_xmm_store_ctx(&c,0x1114,a);
        b=xr_xmm_load_ctx(&c,0xf0001114);
        CHECK(!memcmp(a.ub,b.ub,16));
        for(unsigned j=0;j<4;j++)CHECK(MEM32(0x1114+j*4)==a.u[j]);
        CHECK(!xr_vector_span(&c,0xffc,8,XR_ACCESS_READ));
        CHECK(!xr_vector_span(&c,0x1ff8,16,XR_ACCESS_READ));
        CHECK(!xr_vector_span(&c,0x1001,8,XR_ACCESS_WRITE));
        CHECK(!xr_vector_span(&c,0xfd000000,16,XR_ACCESS_READ));
    }
    int top=g_fp_top;xr_fld(1.5);xr_fadd(2.5);xr_fmul(3);CHECK(xr_fstp()==12&&g_fp_top==top);
    g_fp_control_word=0;xr_fld(16777216.);xr_fadd(1.0);CHECK(xr_fstp()==16777216.);
    CHECK(recomp_frndint(2.5,0)==2&&recomp_frndint(3.5,0)==4&&recomp_frndint(-1.1,0x400)==-2);
    CHECK(recomp_fist(NAN,0,32)==INT32_MIN&&RECOMP_FCMP_CC(2)==0x4500);
    double sine=0;uint16_t cc=0;CHECK(recomp_x87_fsin(&sine,&cc)&&sine==0);
    MEM32(0x2000)=0x12345678;CHECK(RECOMP_ATOMIC_ADD32(XBOX_PTR(0x2000),1)==0x12345678&&MEM32(0x2000)==0x12345679);
    CHECK(RECOMP_ATOMIC_CAS32(XBOX_PTR(0x2000),42,0)==0x12345679&&MEM32(0x2000)==0x12345679);
    CHECK(RECOMP_ATOMIC_CAS32(XBOX_PTR(0x2000),0x12345679,0)==0x12345679&&MEM32(0x2000)==0);
    XBOX_PTR_TYPED(XrLEU32,0x2031)->value=0x01020304;CHECK(MEM32(0x2031)==0x01020304&&MEM8(0x2031)==4);
    MEM32(0x2010)=0x12345678;CHECK(RECOMP_ATOMIC_ADD16(XBOX_PTR(0x2011),1)==0x3456&&MEM32(0x2010)==0x12345778);
    CHECK(RECOMP_ATOMIC_XOR8(XBOX_PTR(0x2010),0xff)==0x78&&MEM8(0x2010)==0x87);
    MEM16(0x2013)=0x1234;CHECK(RECOMP_ATOMIC_XCHG16(XBOX_PTR(0x2013),0xabcd)==0x1234&&MEM16(0x2013)==0xabcd);
    MEM64(0x2021)=UINT64_C(0x123456789abcdef0);CHECK(RECOMP_ATOMIC_CAS64(XBOX_PTR(0x2021),UINT64_C(0x123456789abcdef0),1)==UINT64_C(0x123456789abcdef0)&&MEM64(0x2021)==1);
    Work w={&worker,&imports};XrThread *host=xr_thread_start(increment,&w,65536,16);CHECK(host!=NULL);
    for(unsigned j=0;j<1000;j++)(void)RECOMP_ATOMIC_ADD32(XBOX_PTR(0x2000),1);
    int code=0;if(host)CHECK(xr_thread_join(&host,&code)&&code==1);
    CHECK(MEM32(0x2000)==2000);CHECK(g_mm0.q==0x12345678);CHECK(xr_recomp_detach(&c));
done:xr_thread_guest_destroy(&worker);xr_thread_guest_destroy(&t);xr_nt_destroy(nt);xr_pages_destroy(pages);
}
/* Oracle uses the original packed operations, with no algebraic folding. */
static __attribute__((noinline,optimize("fp-contract=off"))) void
color_reference(RecompMmx m[8],RecompXmm x[8],int mask){
    RecompMmx y=MMX_PADDW(MMX_PUNPCKLBW(m[0],m[4]),m[7]);
    x[0]=XMM_FROM_PI(x[0],MMX_PMADDWD(MMX_PSHUFW(y,80),m[5]));
    x[3]=XMM_FROM_PI(x[3],MMX_PMADDWD(MMX_PSHUFW(y,250),m[5]));
    x[0]=XMM_SHUFFLE(x[0],x[3],0x44);
    m[0]=m[1]=mask?MMX_PSLLD(m[7],20):MMX_ZERO();
    unsigned shifts[]={0,16,8};
    for(unsigned c=0;c<3;c++){
        if(c==0)x[3]=XMM_ADD(XMM_MUL(x[1],x[4]),x[0]);
        if(c==1)x[3]=XMM_ADD(XMM_MUL(x[2],x[7]),x[0]);
        if(c==2){
            x[0]=XMM_ADD(x[0],XMM_MUL(x[2],x[5]));
            x[3]=XMM_MUL(x[1],x[6]);x[0]=XMM_ADD(x[0],x[3]);
        }
        RecompXmm *v=&x[c==2?0:3];
        for(unsigned j=0;j<2;j++){
            if(j)*v=XMM_SHUFFLE(*v,*v,0x2e);
            RecompMmx t=MMX_PSRAD(MMX_FROM_PS(v->f[0],v->f[1],0),15);
            t=MMX_PACKUSWB(MMX_PACKSSDW(t,m[4]),m[4]);
            t=MMX_PUNPCKLWD(MMX_PUNPCKLBW(t,m[4]),m[4]);
            m[2]=MMX_PSLLQ(t,shifts[c]);m[j]=MMX_POR(m[j],m[2]);
        }
    }
}
static __attribute__((noinline)) void test_color4(void){
    uint32_t seed=17;
    for(int mask=0;mask<2;mask++){
        int equal=1;
        for(unsigned k=0;k<512;k++){
            RecompMmx a[8],b[8];RecompXmm x[8],y[8];
            for(unsigned i=0;i<8;i++)for(unsigned j=0;j<4;j++){
                seed=seed*1664525u+1013904223u;
                a[i].uw[j]=seed>>16;
                x[i].f[j]=(float)(int16_t)seed*(i<4?0.00390625f:1.f);
            }
            if(!(k&1)){a[4]=MMX_ZERO();a[5].q=UINT64_C(0x4000400040004000);a[7]=MMX_ZERO();}
            if((k&3)==2){
                a[5].ud[0]=a[5].ud[1]=0x400054fb;
                a[7].q=UINT64_C(0xfff0fff0fff0fff0);
            }
            if(!k){a[0]=MMX_ZERO();a[5].q=a[7].q=UINT64_C(0x8000800080008000);}
            memcpy(b,a,sizeof a);memcpy(y,x,sizeof x);
            color_reference(a,x,mask);xr_mmx_color4(b,y,mask);
            equal&=!memcmp(a,b,sizeof a)&&!memcmp(x,y,sizeof x);
        }
        CHECK(equal);
    }
}

static __attribute__((noinline)) void test_mmx_pair(void){
    /* Compare against the individual guest operations, including
     * half ties, integer-indefinite, saturation and nonzero fillers. */
    static const float inputs[]={-INFINITY,NAN,-0x1p31f,-1.5f,0,0.5f,1.5f,2.5f,
        254.5f,255.5f,32767.5f,32768.f,0x1.fep22f,0x1.fffffep30f,0x1p31f,INFINITY};
    static const unsigned shifts[]={0,1,15,23,31,32,255};
    RecompMmx fill=MMX_ZERO();
    for(unsigned k=0;k<2;k++){
        if(k)fill.q=UINT64_C(0x7a59f37a89abcdef);
        for(unsigned j=0;j<sizeof shifts/sizeof *shifts;j++){
            bool equal=true;
            for(unsigned i=0;i<sizeof inputs/sizeof *inputs;i++){
                volatile float low=inputs[i],high=inputs[sizeof inputs/sizeof *inputs-i-1];
                RecompMmx slow=MMX_FROM_PS(low,high,0);
                slow=MMX_PSRAD(slow,shifts[j]);
                slow=MMX_PACKSSDW(slow,fill);
                slow=MMX_PACKUSWB(slow,fill);
                slow=MMX_PUNPCKLBW(slow,fill);
                slow=MMX_PUNPCKLWD(slow,fill);
                equal&=slow.q==xr_mmx_expand_u8(low,high,shifts[j],fill).q;
            }
            CHECK(equal);
        }
    }
}
static __attribute__((noipa)) void test_planes(void){
        RecompXmm x[8]={0};volatile float coeff[]={-1.f,2.f,5.5f};
        for(unsigned i=0;i<4;i++){
            x[0].f[i]=i+1;x[4].f[i]=i;x[5].f[i]=coeff[0];x[6].f[i]=coeff[1];x[7].f[i]=coeff[2];
        }
        uint32_t bits=xr_xmm_plane_mask(x);
        if(bits!=3&&report)fprintf(report,"plane %x %08x %08x %08x %08x %08x %08x\n",bits,x[1].u[0],x[1].u[1],x[1].u[2],x[1].u[3],x[2].u[1],x[3].u[2]);
        CHECK(bits==3);
        CHECK(x[1].f[3]==1.5f&&x[2].f[1]==-2.f&&x[3].f[2]==6.f);
        bool valid=true;
        for(unsigned j=0;j<64;j++){
            x[0].f[0]=(float)(int)(j%7)-3.f;
            x[0].f[1]=(float)j*0.125f;
            x[0].f[2]=1.f-(float)j;
            RecompXmm a=XMM_MUL(XMM_SHUFFLE(x[0],x[0],0),x[4]);
            RecompXmm b=XMM_MUL(XMM_SHUFFLE(x[0],x[0],0x55),x[5]);
            RecompXmm d=XMM_MUL(XMM_SHUFFLE(x[0],x[0],0xaa),x[6]);
            a=XMM_SUB(XMM_ADD(XMM_ADD(a,b),d),x[7]);
            valid&=xr_xmm_plane_mask(x)==XMM_MOVEMASK(a)&&!memcmp(&a,&x[1],16)
                &&!memcmp(&b,&x[2],16)&&!memcmp(&d,&x[3],16);
        }
        CHECK(valid);

    }

int main(void){WHBProcInit();if(!WHBMountSdCard()){WHBProcShutdown();return 2;}
    const char *root=WHBGetSdCardMountPath();char path[512];snprintf(path,sizeof path,"%s/xr-vector-contract.txt",root);
    report=fopen(path,"w");XrMemory mem={0};CHECK(xr_memory_init(&mem));if(mem.ram){test(&mem,root);xr_memory_shutdown(&mem);}
    test_mmx_pair();test_color4();
    test_planes();
    {
        RecompMmx l,r,t,m;
        l.q=UINT64_C(0x12345678bbccddee);r.q=UINT64_C(0x80008000ffffffff);
        t.q=UINT64_C(0x8000800000000002);m.q=UINT64_C(0x0000ffff55aa55aa);
        RecompMmx sum=MMX_PSLLD(MMX_PADDD(t,r),16);
        RecompMmx a=MMX_POR(MMX_PAND(l,m),sum),b=MMX_POR(MMX_PAND(r,m),sum);
        xr_mmx_butterfly(&t,&l,&r,m);
        CHECK(t.q==sum.q&&l.q==a.q&&r.q==b.q);
    }
    if(report){fprintf(report,"checks=%u\nfail=%u\n",checks,fail);fclose(report);}WHBUnmountSdCard();WHBProcShutdown();return fail?1:0;
}
