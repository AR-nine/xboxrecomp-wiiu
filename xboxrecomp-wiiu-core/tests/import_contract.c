#include "xr_imports.h"
#include <whb/proc.h>
#include <whb/sdcard.h>
#include <string.h>

static FILE *report;static unsigned checks,failed;
#define CHECK(x) do{checks++;if(!(x)){failed++;if(report)fprintf(report,"FAIL %d: %s\n",__LINE__,#x);}}while(0)
static uint32_t call(XrImports *r,unsigned ord,unsigned argc,const uint32_t *a){
    XrImportFrame f={.esp=0x1000,.edx=0xabcdef};
    for(unsigned i=0;i<argc;i++)CHECK(xr_guest_store(r->memory,f.esp+4*i,4,a[i]));
    CHECK(xr_import_dispatch(r,ord,&f)&&f.esp==0x1000+4*argc&&f.edx==0xabcdef);
    return f.eax;
}
static bool match(XrMemory *m,uint32_t va,const uint8_t *expect,size_t n){
    void *p=xr_ram_span(m,va,n);return p&&!memcmp(p,expect,n);
}
static void crypto(XrImports *r){
    XrMemory *m=r->memory;
    const uint8_t empty[]={0xda,0x39,0xa3,0xee,0x5e,0x6b,0x4b,0x0d,0x32,0x55,0xbf,0xef,0x95,0x60,0x18,0x90,0xaf,0xd8,0x07,0x09};
    const uint8_t abc[]={0xa9,0x99,0x3e,0x36,0x47,0x06,0x81,0x6a,0xba,0x3e,0x25,0x71,0x78,0x50,0xc2,0x6c,0x9c,0xd0,0xd8,0x9d};
    const uint8_t longer[]={0x84,0x98,0x3e,0x44,0x1c,0x3b,0xd2,0x6e,0xba,0xae,0x4a,0xa1,0xf9,0x51,0x29,0xe5,0xe5,0x46,0x70,0xf1};
    const uint8_t hmac[]={0xb6,0x17,0x31,0x86,0x55,0x05,0x72,0x64,0xe2,0x8b,0xc0,0xb6,0xfb,0x37,0x8c,0x8e,0xf1,0x46,0xbe,0x00};
    const uint8_t rc4[]={0xbb,0xf3,0x16,0xe8,0xd9,0x40,0xaf,0x0a,0xd3};
    const uint8_t first_word[]={1,0x23,0x45,0x67};
    const char msg[]="abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    CHECK(call(r,335,1,(uint32_t[]){0x2000})==XR_NT_OK);
    CHECK(match(m,0x2000,first_word,4));
    CHECK(call(r,337,2,(uint32_t[]){0x2000,0x2200})==XR_NT_OK&&match(m,0x2200,empty,20));
    CHECK(call(r,335,1,(uint32_t[]){0x2000})==XR_NT_OK);
    CHECK(xr_memory_write(m,0x2300,"abc",3));
    CHECK(call(r,336,3,(uint32_t[]){0x2000,0x2300,1})==XR_NT_OK);
    CHECK(call(r,336,3,(uint32_t[]){0x2000,0x2301,2})==XR_NT_OK);
    CHECK(call(r,337,2,(uint32_t[]){0x2000,0x2200})==XR_NT_OK&&match(m,0x2200,abc,20));
    CHECK(call(r,335,1,(uint32_t[]){0x2000})==XR_NT_OK);
    CHECK(xr_memory_write(m,0x2300,msg,sizeof msg-1));
    CHECK(call(r,336,3,(uint32_t[]){0x2000,0x2300,sizeof msg-1})==XR_NT_OK);
    CHECK(call(r,337,2,(uint32_t[]){0x2000,0x2200})==XR_NT_OK&&match(m,0x2200,longer,20));
    memset(xr_ram_span(m,0x2400,20),0x0b,20);
    CHECK(xr_memory_write(m,0x2300,"Hi There",8));
    CHECK(call(r,340,7,(uint32_t[]){0x2400,20,0x2300,3,0x2303,5,0x2200})==XR_NT_OK&&match(m,0x2200,hmac,20));
    CHECK(xr_memory_write(m,0x2400,"Key",3)&&xr_memory_write(m,0x2300,"Plaintext",9));
    CHECK(call(r,338,3,(uint32_t[]){0x2500,3,0x2400})==XR_NT_OK);
    CHECK(call(r,339,3,(uint32_t[]){0x2500,4,0x2300})==XR_NT_OK);
    CHECK(call(r,339,3,(uint32_t[]){0x2500,5,0x2304})==XR_NT_OK&&match(m,0x2300,rc4,9));
    CHECK(call(r,338,3,(uint32_t[]){0x2500,3,0x2400})==XR_NT_OK);
    CHECK(call(r,339,3,(uint32_t[]){0x2500,9,0x2300})==XR_NT_OK&&match(m,0x2300,(const uint8_t*)"Plaintext",9));
    CHECK(call(r,335,1,(uint32_t[]){0x2000})==XR_NT_OK);
    CHECK(call(r,336,3,(uint32_t[]){0x2000,0,1})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,337,2,(uint32_t[]){0x2000,0x2200})==XR_NT_OK&&match(m,0x2200,empty,20));
}
static void services(XrImports *r,const char *root){
    XrMemory *m=r->memory;char path[512];snprintf(path,sizeof path,"%s/xr-import-test.txt",root);
    FILE *f=fopen(path,"wb");CHECK(f!=NULL);if(!f)return;CHECK(fwrite("test",1,4,f)==4);fclose(f);
    const char guest[]="D:\\xr-import-test.txt";
    CHECK(xr_memory_write(m,0x3000,guest,sizeof guest));
    CHECK(xr_guest_store(m,0x3100,2,sizeof guest-1)&&xr_guest_store(m,0x3102,2,sizeof guest)&&xr_guest_store(m,0x3104,4,0x3000));
    CHECK(xr_guest_store(m,0x3200,4,0)&&xr_guest_store(m,0x3204,4,0x3100)&&xr_guest_store(m,0x3208,4,0));
    CHECK(call(r,202,6,(uint32_t[]){0x3300,0x80000000,0x3200,0x3310,1,0x20})==XR_NT_OK);
    uint64_t h=0;CHECK(xr_guest_load(m,0x3300,4,&h)&&h);
    if(h){CHECK(call(r,198,2,(uint32_t[]){(uint32_t)h,0x3310})==XR_NT_OK);CHECK(xr_nt_close(r->nt,(uint32_t)h)==XR_NT_OK);}
    CHECK(remove(path)==0);
    XrHandle event=0;CHECK(xr_nt_create_event(r->nt,true,true,&event)==XR_NT_OK);
    if(event){CHECK(call(r,234,4,(uint32_t[]){event,0,0,0})==XR_NT_OK);CHECK(xr_nt_close(r->nt,event)==XR_NT_OK);}
    CHECK(call(r,238,0,NULL)==XR_NT_OK);
    CHECK(xr_guest_store(m,0x3400,8,(uint64_t)(int64_t)-10000));
    CHECK(call(r,99,3,(uint32_t[]){0,0,0x3400})==XR_NT_OK);
    CHECK(call(r,151,1,(uint32_t[]){10})==XR_NT_OK);
    CHECK(xr_guest_store(m,0x3500,4,0x89abcdef)&&xr_guest_store(m,0x3504,4,0x89abcdef)&&xr_guest_store(m,0x3508,4,0));
    CHECK(call(r,269,3,(uint32_t[]){0x3500,12,0x89abcdef})==8);
}
int main(void){
    WHBProcInit();if(!WHBMountSdCard()){WHBProcShutdown();return 2;}
    const char *root=WHBGetSdCardMountPath();char path[512];snprintf(path,sizeof path,"%s/xr-import-contract.txt",root);report=fopen(path,"w");
    XrMemory mem={0};CHECK(xr_memory_init(&mem));
    if(mem.ram){XrMounts mounts={root,root,root,root};XrNt *nt=xr_nt_create(&mounts);CHECK(nt!=NULL);if(nt){XrImports r={&mem,nt,NULL};crypto(&r);services(&r,root);xr_nt_destroy(nt);}xr_memory_shutdown(&mem);}
    if(report){fprintf(report,"checks=%u\nfail=%u\n",checks,failed);fclose(report);}
    WHBUnmountSdCard();WHBProcShutdown();return failed?1:0;
}
