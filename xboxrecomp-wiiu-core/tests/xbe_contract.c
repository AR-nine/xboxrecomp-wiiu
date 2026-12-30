#include "xr_xbe_loader.h"
#include "xr_telemetry.h"
#include "recomp_types.h"
#include <whb/proc.h>
#include <whb/sdcard.h>
static FILE *report;static unsigned checks,fail;
#define CHECK(x) do{checks++;if(!(x)){fail++;if(report)fprintf(report,"FAIL %d: %s\n",__LINE__,#x);}}while(0)
extern void xr_test_generated_entry(void);
extern void xr_test_generated_callee(void);
static void le32(uint8_t *p,uint32_t v){for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(v>>(8*i));}
static uint8_t fixture[0x700];
static void build(bool debug){
    memset(fixture,0,sizeof fixture);memcpy(fixture,"XBEH",4);
    le32(fixture+0x104,0x10000);le32(fixture+0x108,0x400);le32(fixture+0x10c,0x4000);
    le32(fixture+0x110,0x178);le32(fixture+0x11c,3);le32(fixture+0x120,0x10200);
    le32(fixture+0x128,0x11000^(debug?0x94859d4bu:0xa8fc57abu));
    le32(fixture+0x12c,0x120a0);le32(fixture+0x130,65536);
    le32(fixture+0x154,0x10190); /* debug Unicode filename pointer, not a thunk */
    le32(fixture+0x158,0x12080^(debug?0xefb1f152u:0x5b6d40b6u));
    uint32_t s[3][5]={{4,0x11000,0x100,0x400,0x100},{1,0x12000,0x1000,0x500,0x100},{1,0x13000,0x1000,0,0}};
    for(unsigned i=0;i<3;i++)for(unsigned j=0;j<5;j++)le32(fixture+0x200+56*i+4*j,s[i][j]);
    fixture[0x400]=0x90; /* arbitrary test data; never executed as machine code */
    le32(fixture+0x501,0x12345678);le32(fixture+0x580,0x8000007f);
    le32(fixture+0x5a0,0x120c0);le32(fixture+0x5a4,0x120c8);le32(fixture+0x5a8,0x120d0);
    le32(fixture+0x5b0,16);le32(fixture+0x5c4,0xabcdef01);le32(fixture+0x5d0,0xffffffff);
}
static XrXbeStatus load(const char *path,XrMemory *mem,XrXbeImage *img,XrXbeDiagnostic *d){
    FILE *f=fopen(path,"wb");if(!f)return XR_XBE_IO;
    bool ok=fwrite(fixture,1,sizeof fixture,f)==sizeof fixture;if(fclose(f)||!ok)return XR_XBE_IO;
    f=fopen(path,"rb");if(!f)return XR_XBE_IO;XrXbeStatus st=xr_xbe_load(f,mem,img,d);fclose(f);return st;
}
static bool callee(XrGuestThread *t,void *ctx){(void)t;(void)ctx;xr_test_generated_callee();return true;}
static bool entry(XrGuestThread *t,void *ctx){(void)t;(void)ctx;xr_test_generated_entry();return true;}
static unsigned manual_hits;
static void dispatch_probe(void){manual_hits++;}
static void dispatch_contract(XrMemory *mem,XrImports *imports,XrGuestThread *thread){
    XrIcallTable *t=xr_icall_create(6);CHECK(t!=NULL);if(!t)return;
    CHECK(xr_icall_add_manual(t,0x110ff,dispatch_probe));
    CHECK(xr_icall_add_manual(t,0x11001,dispatch_probe));
    CHECK(xr_icall_add_manual(t,0x10fff,dispatch_probe));
    CHECK(xr_icall_add(t,0x11000,callee,NULL));
    CHECK(xr_icall_add_manual(t,0x14001,dispatch_probe));
    CHECK(!xr_icall_has_target(t,0x11001)&&!xr_icall_lookup_manual(t,0x11001));
    CHECK(xr_icall_seal(t)&&!xr_icall_seal(t));
    CHECK(!xr_icall_add_manual(t,0x11002,dispatch_probe));
    CHECK(xr_icall_has_target(t,0x11000)&&!xr_icall_lookup_manual(t,0x11000));
    CHECK(xr_icall_lookup_manual(t,0x11001)==dispatch_probe&&xr_icall_has_target(t,0x110ff));
    CHECK(xr_icall_has_target(t,0x10fff)&&xr_icall_has_target(t,0x14001));
    CHECK(!xr_icall_has_target(t,0x11002)&&!xr_icall_has_target(t,0x10ffe));
    CHECK(!xr_icall_has_target(t,0x12001)&&!xr_icall_has_target(t,0x15001));
    CHECK(!xr_icall_has_target(t,0xfff)&&!xr_icall_has_target(t,0xfe000004));
    manual_hits=0;
    CHECK(xr_icall(t,imports,thread,0x11001)&&manual_hits==1);
    uint8_t *protect=mem->page_protect+0x11;
    uint8_t prior=__atomic_exchange_n(protect,2,__ATOMIC_ACQ_REL);
    CHECK(!xr_icall(t,imports,thread,0x11001)&&manual_hits==1);
    __atomic_store_n(protect,prior,__ATOMIC_RELEASE);
    CHECK(xr_icall(t,imports,thread,0x11001)&&manual_hits==2);
    xr_icall_destroy(t);
    t=xr_icall_create(2);CHECK(t!=NULL);if(!t)return;
    CHECK(xr_icall_add_manual(t,0x11001,dispatch_probe)&&xr_icall_add(t,0x11001,callee,NULL));
    CHECK(!xr_icall_seal(t)&&!xr_icall_has_target(t,0x11001));
    xr_icall_destroy(t);

    /* REP across a page and overlapping forward/backward copies through
     * a RAM alias. Each new source word sees the previous store. */
    uint32_t eax0=g_eax,ecx0=g_ecx,esi0=g_esi,edi0=g_edi;int df0=g_df;
    g_df=0;g_ecx=4;g_edi=0x12ffb;g_eax=0xa1b2c3d4;
    xr_recomp_rep_store(4);
    CHECK(g_edi==0x1300b&&!g_ecx&&MEM_READ32(0x12fff)==g_eax&&MEM_READ32(0x13007)==g_eax);
    MEM_WRITE16(0x12ff8,0x1234);g_ecx=6;g_esi=0x12ff8;g_edi=0x80012ffa;
    xr_recomp_rep_move(2);
    CHECK(!g_ecx&&g_esi==0x13004&&g_edi==0x80013006&&MEM_READ16(0x13004)==0x1234);
    MEM_WRITE16(0x13004,0x5678);g_df=1;g_ecx=6;g_esi=0x13004;g_edi=0x13002;
    xr_recomp_rep_move(2);
    CHECK(!g_ecx&&g_esi==0x12ff8&&g_edi==0x12ff6&&MEM_READ16(0x12ff8)==0x5678);
    g_df=df0;g_eax=eax0;g_ecx=ecx0;g_esi=esi0;g_edi=edi0;
}
static void good(const char *path,XrMemory *mem,const char *root,bool debug){
    build(debug);XrXbeImage img={0};XrXbeDiagnostic d={0};
    XrXbeStatus st=load(path,mem,&img,&d);CHECK(st==XR_XBE_OK);
    if(st!=XR_XBE_OK){if(report)fprintf(report,"load=%s detail=%08x\n",xr_xbe_status_name(st),d.detail);return;}
    CHECK(img.debug==debug&&img.entry==0x11000&&img.thunks==0x12080&&img.thunk_count==1&&img.tls==0x120a0);
    CHECK(g_xbox_mem_offset==(ptrdiff_t)(uintptr_t)mem->ram);
    CHECK((uintptr_t)g_xbox_mem_offset+img.entry==(uintptr_t)xr_ram_span(mem,img.entry,1));
    CHECK(g_xbox_code_lo==0x11000&&g_xbox_code_hi==0x11100);
    CHECK(g_icall_count==0&&g_icall_trace_idx==0&&!xr_recomp_image_available());
    XrIcallTrace trace;xr_recomp_trace_snapshot(&trace);CHECK(trace.count==0&&trace.index==0&&trace.targets[0]==0);
    XrXbeImage other={0};CHECK(load(path,mem,&other,&d)==XR_XBE_ARGUMENT&&!other.memory);
    CHECK(g_xbox_code_lo==0x11000&&g_xbox_code_hi==0x11100);
    uint64_t u=0;CHECK(xr_guest_load(mem,0x11000,1,&u)&&u==0x90);
    CHECK(xr_guest_load(mem,0x13000,8,&u)&&u==0);
    CHECK(xr_guest_load(mem,0x120fc,8,&u)&&u==0);
    CHECK(xr_guest_load(mem,img.thunks,4,&u)&&u==0xfe0001fc);
    CHECK(xr_guest_load(mem,0x120d0,4,&u)&&u==0u-img.initial_thread.tls_block_bytes/4);
    CHECK(xr_guest_load(mem,img.initial_thread.tls+8,4,&u)&&u==0xabcdef01);
    CHECK(xr_guest_load(mem,img.initial_thread.tls+12,8,&u)&&u==0);
    uint64_t fs4=0,index=0,slot=0;CHECK(xr_fs_load(&img.initial_thread,4,4,&fs4));
    CHECK(xr_guest_load(mem,0x120d0,4,&index));
    CHECK(xr_guest_load(mem,(uint32_t)(fs4+index*4),4,&slot)&&slot==img.initial_thread.tls+4);
    CHECK(xr_guest_load(mem,(uint32_t)slot,4,&u)&&u==0);
    XrMounts mounts={root,root,root,root};XrNt *nt=xr_nt_create(&mounts);XrIcallTable *calls=xr_icall_create(2);
    CHECK(nt&&calls);if(nt&&calls){
        XrImports imports={mem,nt,img.pages};CPUContext c={0};
        CHECK(xr_icall_add(calls,img.entry,entry,NULL)&&xr_icall_add(calls,0x11004,callee,NULL)&&xr_icall_seal(calls));
        bool attached=xr_recomp_attach(&c,&img.initial_thread,&imports,calls);CHECK(attached);
        if(attached){
            uint32_t sp=g_esp;PUSH32(g_esp,0x123456u);RECOMP_ICALL(img.entry);
            CHECK(g_esp==sp&&g_eax==0x13579bdf&&g_ebx==255&&g_esi==0x12345678&&g_edi>0&&g_ecx==img.initial_thread.fs);
            CHECK(MEM32(0x12001)==0x12345778&&MEM32(0x12007)==0x12345768);
            CHECK(MEMF(0x12013)==2.5f&&MEMD(0x12023)==3.5&&MEM64(0x12019)==UINT64_C(0x0102030405060708));
            CHECK(MEM8(0x12010)==0);
            unsigned char bytes[4];CHECK(xr_memory_read(mem,0x12001,bytes,4)&&bytes[0]==0x78&&bytes[1]==0x57&&bytes[2]==0x34&&bytes[3]==0x12);
            xr_recomp_trace_snapshot(&trace);
            CHECK(trace.count==3&&trace.index==3&&trace.targets[0]==img.entry&&trace.targets[1]==0xfe0001fc&&trace.targets[2]==0x11004);
            PUSH32(g_esp,0x1234);CHECK(!xr_recomp_try_icall(0xfe003ffcu)&&g_esp==sp-4);g_esp=sp;
            PUSH32(g_esp,0x1234);CHECK(!xr_recomp_try_icall(0x11100)&&g_esp==sp-4);g_esp=sp;
            for(unsigned i=0;i<20;i++){PUSH32(g_esp,0x1234);RECOMP_ICALL(0x11004);}
            xr_recomp_trace_snapshot(&trace);
            CHECK(trace.count==25&&trace.index==25&&g_icall_count==25&&g_icall_trace_idx==25);
            XrIcallTrace sample={0};
            CHECK(!xr_recomp_trace_try_snapshot(NULL));
            CHECK(xr_recomp_trace_try_snapshot(&sample)&&sample.count==trace.count&&sample.index==trace.index&&
                  !memcmp(sample.targets,trace.targets,sizeof trace.targets));
            for(unsigned i=0;i<ICALL_TRACE_SIZE;i++)CHECK(trace.targets[i]==0x11004&&g_icall_trace[i]==0x11004);
            CHECK(g_esp==sp);
            dispatch_contract(mem,&imports,&img.initial_thread);
            uint32_t section=0x10200+56*2;
            CHECK(MEM32(section+24)==1);
            MEM32(0x13000)=0x12345678;
            PUSH32(g_esp,section);PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+328*4)&&g_eax==0&&g_esp==sp&&MEM32(section+24)==0&&MEM32(0x13000)==0);
            PUSH32(g_esp,section);PUSH32(g_esp,0);CHECK(xr_recomp_try_icall(0xfe000000u+327*4)&&g_eax==0&&g_esp==sp&&MEM32(section+24)==1&&MEM32(0x13000)==0);
            CHECK(xr_xbe_section_reference(mem,section,true)==0&&MEM32(section+24)==2);
            CHECK(xr_xbe_section_reference(mem,section,false)==0&&MEM32(section+24)==1);
            CHECK(xr_xbe_section_reference(mem,section+4,true)==XR_NT_INVALID_PARAMETER);
            CHECK(xr_xbe_section_reference(mem,0x10200,false)==0&&MEM8(0x11000)==0x90);
            CHECK(xr_xbe_section_reference(mem,0x10200,true)==0&&MEM32(0x10218)==1);
            CHECK(xr_recomp_detach(&c));
        }
    }xr_icall_destroy(calls);xr_nt_destroy(nt);
    xr_xbe_unload(&img);CHECK(!img.memory&&xr_guest_load(mem,0x12001,4,&u)&&u==0);
    CHECK(!g_xbox_mem_offset&&!g_xbox_code_lo&&!g_xbox_code_hi&&xr_recomp_image_available());
    xr_recomp_trace_snapshot(&trace);CHECK(!trace.count&&!trace.index&&!trace.targets[0]);
}
static void bad(const char *path,XrMemory *mem){
    XrXbeImage x={0};XrXbeDiagnostic d;uint64_t u;
    build(false);fixture[0]='?';CHECK(load(path,mem,&x,&d)==XR_XBE_HEADER&&!x.memory);
    build(false);le32(fixture+0x104,0x20000);CHECK(load(path,mem,&x,&d)==XR_XBE_HEADER);
    build(false);le32(fixture+0x15c,0x101a0);CHECK(load(path,mem,&x,&d)==XR_XBE_HEADER);
    build(false);le32(fixture+0x11c,0xffffffff);CHECK(load(path,mem,&x,&d)==XR_XBE_HEADER);
    build(false);le32(fixture+0x10c,0xffffffff);CHECK(load(path,mem,&x,&d)==XR_XBE_HEADER);
    build(false);le32(fixture+0x200+56+4,0x11080);CHECK(load(path,mem,&x,&d)==XR_XBE_SECTION&&d.detail==1);
    build(false);le32(fixture+0x200+12,0xffffff00);CHECK(load(path,mem,&x,&d)==XR_XBE_SECTION);
    build(false);le32(fixture+0x128,0x12000^0xa8fc57ab);CHECK(load(path,mem,&x,&d)==XR_XBE_ENTRY);
    build(false);le32(fixture+0x158,0x12081^0x5b6d40b6);CHECK(load(path,mem,&x,&d)==XR_XBE_THUNK);
    build(false);le32(fixture+0x580,0x80000fff);CHECK(load(path,mem,&x,&d)==XR_XBE_IMPORT&&d.detail==4095);
    CHECK(d.import_count==1&&d.missing_count==1&&xr_xbe_missing_import(&d,4095));
    build(false);le32(fixture+0x580,0x80000ffe);le32(fixture+0x584,0x80000fff);
    le32(fixture+0x588,0x80000ffe);
    CHECK(load(path,mem,&x,&d)==XR_XBE_IMPORT&&d.detail==4094);
    CHECK(d.import_count==3&&d.missing_count==2&&xr_xbe_missing_import(&d,4094)&&xr_xbe_missing_import(&d,4095)&&!xr_xbe_missing_import(&d,4096));
    le32(fixture+0x58c,0x12345678);
    CHECK(load(path,mem,&x,&d)==XR_XBE_THUNK&&d.detail==0x12345678);
    build(false);le32(fixture+0x158,0x120fc^0x5b6d40b6);le32(fixture+0x5fc,0x8000007f);CHECK(load(path,mem,&x,&d)==XR_XBE_THUNK);
    build(false);le32(fixture+0x5a4,0x13004);CHECK(load(path,mem,&x,&d)==XR_XBE_TLS);
    build(false);le32(fixture+0x5ac,0x120e0);le32(fixture+0x5e0,0x11000);CHECK(load(path,mem,&x,&d)==XR_XBE_TLS);
    CHECK(!x.memory&&xr_guest_load(mem,0x12080,4,&u)&&u==0);
    CHECK(!g_xbox_mem_offset&&!g_xbox_code_lo&&!g_xbox_code_hi&&xr_recomp_image_available());
}
static void minimal(const char *path,XrMemory *mem){
    build(false);le32(fixture+0x12c,0);le32(fixture+0x158,0x5b6d40b6u);
    le32(fixture+0x200+56*2,4); /* a second executable section, virtual/BSS only */
    XrXbeImage x={0};XrXbeDiagnostic d;
    CHECK(load(path,mem,&x,&d)==XR_XBE_OK);
    CHECK(x.memory&&x.initial_thread.fs&&x.tls==0&&x.thunks==0&&x.thunk_count==0);
    CHECK(g_xbox_code_lo==0x11000&&g_xbox_code_hi==0x14000);
    xr_xbe_unload(&x);
}
/* Independently authored PE-style data descriptors inside a loaded XBE,
 * with buffers in a separate read-only section. No title data is required. */
static uint32_t link_call(XrImports *r,uint32_t stack,unsigned ord,uint32_t name,uint32_t target){
    unsigned argc=ord==67?2:1;
    XrImportFrame f={.esp=stack-argc*4,.edx=0xabcdef01};
    CHECK(xr_guest_store(r->memory,f.esp,4,name));
    if(argc==2)CHECK(xr_guest_store(r->memory,f.esp+4,4,target));
    CHECK(xr_import_dispatch(r,ord,&f)&&f.esp==stack&&f.edx==0xabcdef01);
    return f.eax;
}
static void image_string(uint32_t descriptor,const char *str,unsigned *offset){
    unsigned n=strlen(str);
    CHECK(*offset+n<0xe0);
    le32(fixture+descriptor,n|(n<<16)); /* counted, no terminating NUL required */
    le32(fixture+descriptor+4,0x13000+*offset);
    memcpy(fixture+0x600+*offset,str,n);
    *offset+=n;
}
static void link_image(const char *file,XrMemory *mem,const char *root){
    build(false);
    le32(fixture+0x200+56*2,0); /* read-only data section */
    le32(fixture+0x200+56*2+12,0x600);
    le32(fixture+0x200+56*2+16,0x100);
    le32(fixture+0x580,0x80000043);le32(fixture+0x584,0x80000045);
    const char *names[]={"\\??\\u:","\\??\\T:\\","\\DosDevices\\z:","\\??\\D:\\"};
    const char *targets[]={"\\Device\\Harddisk0\\partition1\\","\\Device\\Harddisk0\\partition1\\TDATA","\\device\\harddisk0\\PARTITION5","\\Device\\CdRom0\\"};
    const char *drives[]={"U:\\child","T:\\child","Z:\\child","D:\\child"};
    const char *native[]={"\\Device\\Harddisk0\\partition1\\child","\\Device\\Harddisk0\\partition1\\TDATA\\child","\\Device\\Harddisk0\\partition5\\child","\\Device\\CdRom0\\child"};
    unsigned offset=0;
    for(unsigned i=0;i<4;i++){
        image_string(0x530+i*16,names[i],&offset);
        image_string(0x538+i*16,targets[i],&offset);
    }
    memcpy(fixture+0x6e0,fixture+0x530,16); /* read-only descriptor variant */
    XrXbeImage img={0};XrXbeDiagnostic d;
    XrXbeStatus status=load(file,mem,&img,&d);CHECK(status==XR_XBE_OK);
    if(status!=XR_XBE_OK)return;
    CHECK(img.thunk_count==2);
    char roots[4][512];for(unsigned i=0;i<4;i++)snprintf(roots[i],sizeof roots[i],"%s/xr-image-link-mount-%u",root,i);
    XrMounts mounts={roots[0],roots[1],roots[2],roots[3]};XrNt *nt=xr_nt_create(&mounts);
    CHECK(nt);
    if(nt){
        /* The loader currently maps image pages RW; emulate explicit page
         * protection here to prove both descriptor and buffer need READ only. */
        mem->page_protect[0x13000/4096]=2;
        CHECK(xr_memory_access(mem,0x13000,0x100,XR_ACCESS_READ)&&!xr_ram_span(mem,0x13000,1));
        XrImports r={mem,nt,img.pages};uint32_t stack=img.initial_thread.frame.esp;
        for(unsigned i=0;i<4;i++){
            uint32_t name=0x12030+i*16,target=name+8;
            CHECK(link_call(&r,stack,67,name,target)==XR_NT_OK);
            CHECK(link_call(&r,stack,67,name,target)==XR_NT_NAME_COLLISION);
            char a[1024],b[1024],queried[128];size_t length=0;XrHandle h=0;
            CHECK(xr_nt_path(nt,drives[i],a,sizeof a,false)==0&&xr_nt_path(nt,native[i],b,sizeof b,false)==0&&!strcmp(a,b));
            CHECK(xr_nt_link_open(nt,names[i],&h)==0&&h);
            CHECK(xr_nt_link_query(nt,h,queried,sizeof queried,&length)==0&&length==strlen(targets[i])&&!strcmp(queried,targets[i]));
            CHECK(link_call(&r,stack,69,name,0)==0);
            CHECK(link_call(&r,stack,69,name,0)==XR_NT_NAME_NOT_FOUND);
            CHECK(xr_nt_link_query(nt,h,queried,sizeof queried,&length)==0&&!strcmp(queried,targets[i]));
            CHECK(xr_nt_close(nt,h)==0);
            if(i==1)CHECK(xr_nt_path(nt,"T:\\child",a,sizeof a,false)==0&&strstr(a,roots[1])==a);
        }
        CHECK(link_call(&r,stack,67,0x130e0,0x130e8)==0);
        CHECK(link_call(&r,stack,69,0x130e0,0)==0);
        /* Same-letter registration points to the underlying mount, not itself. */
        CHECK(xr_nt_link_create(nt,"T:","T:\\")==0);
        char a[1024];CHECK(xr_nt_path(nt,"T:\\child",a,sizeof a,false)==0&&strstr(a,roots[1])==a);
        CHECK(xr_nt_link_delete(nt,"\\??\\t:\\")==0);
        CHECK(xr_nt_link_create(nt,"D:","U:\\")==XR_NT_INVALID_PARAMETER);
        CHECK(xr_nt_link_create(nt,"U:","D:\\")==XR_NT_INVALID_PARAMETER);
        CHECK(xr_nt_link_create(nt,"Z:","U:\\")==XR_NT_INVALID_PARAMETER);
        CHECK(xr_nt_link_create(nt,"T:","U:\\..\\escape")==XR_NT_ACCESS_DENIED);
        CHECK(xr_nt_link_create(nt,"D:","\\Device\\CdRom0")==0);
        CHECK(xr_nt_path(nt,"D:\\child",a,sizeof a,true)==XR_NT_ACCESS_DENIED);
        CHECK(xr_nt_link_delete(nt,"D:")==0);
        /* Invalid descriptor/buffer, lengths, and NOACCESS remain rejected. */
        CHECK(link_call(&r,stack,67,0xfe000000,0x12038)==XR_NT_INVALID_PARAMETER);
        CHECK(link_call(&r,stack,67,0x03fffffc,0x12038)==XR_NT_INVALID_PARAMETER);
        CHECK(xr_guest_store(mem,0x12034,4,0x03fffffe));
        CHECK(link_call(&r,stack,67,0x12030,0x12038)==XR_NT_INVALID_PARAMETER);
        CHECK(xr_guest_store(mem,0x12034,4,0xfe000000));
        CHECK(link_call(&r,stack,67,0x12030,0x12038)==XR_NT_INVALID_PARAMETER);
        CHECK(xr_guest_store(mem,0x12034,4,0x13000));
        CHECK(xr_guest_store(mem,0x12030,2,0xffff));
        CHECK(link_call(&r,stack,67,0x12030,0x12038)==XR_NT_INVALID_PARAMETER);
        mem->page_protect[0x13000/4096]=1;
        CHECK(link_call(&r,stack,67,0x130e0,0x130e8)==XR_NT_INVALID_PARAMETER);
        CHECK(link_call(&r,stack,69,0x130e0,0)==XR_NT_INVALID_PARAMETER);
        mem->page_protect[0x13000/4096]=0;
        xr_nt_destroy(nt);
    }
    xr_xbe_unload(&img);CHECK(!img.memory);
}
/* Static initialized KEVENTs in a writable synthetic XBE data section.
 * The first KeSetEvent must not depend on a prior KeInitializeEvent. */
static uint32_t event_call(XrImports *r,uint32_t stack,unsigned ord,unsigned argc,const uint32_t *args){
    XrImportFrame f={.esp=stack-argc*4,.edx=0xabcdef01};
    for(unsigned i=0;i<argc;i++)CHECK(xr_guest_store(r->memory,f.esp+i*4,4,args[i]));
    CHECK(xr_import_dispatch(r,ord,&f)&&f.esp==stack&&f.edx==0xabcdef01);
    return f.eax;
}
typedef struct {XrNt *nt;XrMemory *m;uint32_t event;XrNtStatus result;} EventWaitJob;
static int event_wait_worker(void *arg){
    EventWaitJob *j=arg;int64_t timeout=-2000000;
    j->result=xr_ke_wait_many_guest(j->nt,j->m,&j->event,1,false,&timeout,0,false);return 0;
}
static void event_image(const char *file,XrMemory *m,const char *root){
    build(false);
    const uint32_t sync=0x12040,manual=0x12050,poll=0x12060,array=0x12068,fresh=0x12010;
    le32(fixture+0x540,0x00040001);le32(fixture+0x548,sync+8);le32(fixture+0x54c,sync+8);
    le32(fixture+0x550,0x00100000); /* upstream byte-sized header */le32(fixture+0x558,manual+8);le32(fixture+0x55c,manual+8);
    le32(fixture+0x568,sync);le32(fixture+0x56c,manual);
    XrXbeImage img={0};XrXbeDiagnostic d;
    XrXbeStatus status=load(file,m,&img,&d);CHECK(status==XR_XBE_OK);if(status!=XR_XBE_OK)return;
    XrMounts mounts={root,root,root,root};XrNt *nt=xr_nt_create(&mounts);CHECK(nt!=NULL);
    if(nt){
        XrImports r={m,nt,img.pages};uint32_t stack=img.initial_thread.frame.esp;
        uint64_t v=0;bool prior=false;
        char logpath[512];snprintf(logpath,sizeof logpath,"%s/xr-event-image.log",root);
        FILE *log=fopen(logpath,"w");bool tracing=log&&xr_telemetry_begin(log);CHECK(tracing);
#define EV(ord,...) event_call(&r,stack,ord,sizeof((uint32_t[]){__VA_ARGS__})/4,(uint32_t[]){__VA_ARGS__})
#define STATE(va,val) (xr_guest_load(m,(va)+4,4,&v)&&v==(val))
        CHECK(EV(145,sync,1,0)==0&&STATE(sync,1));
        CHECK(EV(145,sync,1,0)==1&&STATE(sync,1));
        CHECK(EV(159,sync,0,0,0,poll)==0&&STATE(sync,0));
        CHECK(EV(159,sync,0,0,0,poll)==XR_NT_TIMEOUT);
        CHECK(EV(145,manual,1,0)==0&&STATE(manual,1));
        CHECK(EV(159,manual,0,0,0,poll)==0&&STATE(manual,1));
        CHECK(EV(159,manual,0,0,0,poll)==0&&STATE(manual,1));
        CHECK(EV(138,manual)==1&&STATE(manual,0));
        CHECK(EV(138,manual)==0);
        CHECK(EV(123,sync,0,0)==0&&STATE(sync,0));
        CHECK(EV(145,sync,0,0)==0&&EV(123,sync,0,0)==1&&STATE(sync,0));
        CHECK(EV(158,2,array,0,0,0,0,poll,0)==XR_NT_TIMEOUT);
        CHECK(EV(145,manual,0,0)==0);
        CHECK(EV(158,2,array,0,0,0,0,poll,0)==XR_NT_TIMEOUT&&STATE(manual,1));
        CHECK(EV(158,2,array,1,0,0,0,poll,0)==1&&STATE(manual,1));
        CHECK(EV(145,sync,0,0)==0);
        CHECK(EV(158,2,array,0,0,0,0,poll,0)==0&&STATE(sync,0)&&STATE(manual,1));
        CHECK(xr_guest_store(m,array+4,4,sync|0x80000000u));
        CHECK(EV(158,2,array,0,0,0,0,poll,0)==XR_NT_INVALID_PARAMETER);
        CHECK(EV(138,manual)==1);
        CHECK(EV(108,fresh,1,1)==0&&STATE(fresh,1));
        CHECK(xr_guest_load(m,fresh,4,&v)&&v==0x00040001);
        CHECK(xr_guest_load(m,fresh+8,4,&v)&&v==fresh+8&&xr_guest_load(m,fresh+12,4,&v)&&v==fresh+8);
        CHECK(xr_ke_event_guest(nt,m,fresh,XR_EVENT_READ,&prior)==0&&prior);
        CHECK(xr_ke_event_guest(nt,m,fresh,XR_EVENT_RESET,NULL)==0&&STATE(fresh,0));
        CHECK(EV(108,fresh,0,1)==0&&STATE(fresh,1));
        CHECK(EV(159,fresh,0,0,0,poll)==0&&STATE(fresh,1));
        CHECK(EV(145,0,1,0)==XR_NT_INVALID_HANDLE);
        CHECK(EV(145,sync+1,1,0)==XR_NT_INVALID_HANDLE);
        CHECK(EV(145,0xfd000000,1,0)==XR_NT_INVALID_HANDLE);
        CHECK(xr_guest_store(m,sync,1,2)&&EV(145,sync,1,0)==XR_NT_INVALID_HANDLE);
        CHECK(xr_guest_store(m,sync,1,1));
        /* A real CafeOS waiter observes the direct signal, including mirrors.
         * No host registry entry is created by KeInitializeEvent. */
        EventWaitJob job={nt,m,sync|0x80000000u,XR_NT_INVALID_PARAMETER};
        XrThread *t=xr_thread_start(event_wait_worker,&job,65536,16);CHECK(t!=NULL);
        if(t){xr_sleep_ns(10000000);CHECK(EV(145,sync,1,0)==0);int rc=-1;
            CHECK(xr_thread_join(&t,&rc)&&rc==0&&job.result==0&&STATE(sync,0));}
        /* Direct inline writes and normal NT handles remain interoperable. */
        CHECK(xr_guest_store(m,sync+4,4,1)&&EV(159,sync,0,0,0,poll)==0&&STATE(sync,0));
        XrHandle h=0;CHECK(xr_nt_create_event(nt,false,false,&h)==0);
        uint32_t ref=0;CHECK(xr_nt_reference_object(nt,m,h,0,&ref)==0);
        if(ref){CHECK(EV(145,ref,1,0)==0&&STATE(ref,1));int64_t zero=0;
            CHECK(xr_nt_wait(nt,h,&zero)==0&&STATE(ref,0));CHECK(xr_nt_dereference_object(nt,m,ref)==0);}
        CHECK(xr_nt_close(nt,h)==0);
        if(tracing)xr_telemetry_end();
        if(log)fclose(log);
        log=fopen(logpath,"r");CHECK(log!=NULL);
        if(log){char line[1024];bool prior1=false,false_error=false;
            while(fgets(line,sizeof line,log)){
                if(strstr(line,"ordinal=145 dispatched=1 eax=00000001")){
                    prior1|=strstr(line,"return_kind=long")!=NULL;
                    false_error|=strstr(line,"kernel_error")!=NULL;
                }
            }fclose(log);CHECK(prior1&&!false_error);
        }
#undef STATE
#undef EV
        xr_nt_destroy(nt);
    }
    xr_xbe_unload(&img);
}
int main(void){
    WHBProcInit();if(!WHBMountSdCard()){WHBProcShutdown();return 2;}
    const char *root=WHBGetSdCardMountPath();char path[512],file[512];
    snprintf(path,sizeof path,"%s/xr-xbe-contract.txt",root);snprintf(file,sizeof file,"%s/xr-synthetic-fixture.xbe",root);
    report=fopen(path,"w");XrMemory mem={0};CHECK(xr_memory_init(&mem));
    if(mem.ram){good(file,&mem,root,false);good(file,&mem,root,true);bad(file,&mem);minimal(file,&mem);link_image(file,&mem,root);event_image(file,&mem,root);xr_memory_shutdown(&mem);}
    remove(file);if(report){fprintf(report,"checks=%u\nfail=%u\n",checks,fail);fclose(report);}
    WHBUnmountSdCard();WHBProcShutdown();return fail?1:0;
}
