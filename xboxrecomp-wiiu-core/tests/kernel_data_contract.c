#include "xr_kernel_data.h"
#include "xr_icall.h"
#include "xr_io.h"
#include "xr_nt_guest.h"
#include "xr_telemetry.h"
#include <whb/proc.h>
#include <whb/sdcard.h>
#include <string.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
static FILE *report;static unsigned checks,failed;
#define CHECK(x) do{checks++;if(!(x)){failed++;if(report)fprintf(report,"FAIL %d: %s\n",__LINE__,#x);}}while(0)
static uint32_t call(XrImports *r,unsigned ord,unsigned argc,const uint32_t *a){
    XrImportFrame f={.esp=0x1000,.edx=0xabcdef};
    for(unsigned i=0;i<argc;i++)CHECK(xr_guest_store(r->memory,f.esp+4*i,4,a[i]));
    CHECK(xr_import_dispatch(r,ord,&f)&&f.esp==0x1000+4*argc&&f.edx==0xabcdef);
    return f.eax;
}
static uint64_t load(XrMemory *m,uint32_t a,unsigned n){uint64_t v=0;CHECK(xr_guest_load(m,a,n,&v));return v;}
static void string_desc(XrMemory *m,uint32_t a,uint32_t p,unsigned len,unsigned cap){
    CHECK(xr_guest_store(m,a,2,len)&&xr_guest_store(m,a+2,2,cap)&&xr_guest_store(m,a+4,4,p));
}
static uint32_t raw_tick(XrMemory *m,uint32_t a){return __builtin_bswap32(__atomic_load_n((uint32_t *)(void *)(m->ram+a),__ATOMIC_RELAXED));}
static bool tick_forward(uint32_t a,uint32_t b){return a&&b&&(uint32_t)(b-a)<0x80000000u;}
static int tick_reader(void *arg){
    XrMemory *m=arg;uint32_t a=xr_kernel_data_address(m,156),prev=0;uint64_t v=0;
    uint64_t start=xr_monotonic_ns();
    do{if(!xr_guest_load(m,a|0x80000000u,4,&v)||!v||(prev&&!tick_forward(prev,(uint32_t)v)))return 1;prev=(uint32_t)v;}
    while(xr_monotonic_ns()-start<UINT64_C(20000000));return 0;
}
static void data_tests(XrMemory *m){
    uint32_t tick=xr_kernel_data_address(m,156),ver=xr_kernel_data_address(m,324),image=xr_kernel_data_address(m,326);
    CHECK(tick>=XR_KERNEL_DATA_BASE&&ver>=XR_KERNEL_DATA_BASE&&image>=XR_KERNEL_DATA_BASE);
    CHECK(xr_kernel_data_address(m,323)==0&&xr_kernel_data_address(m,16)!=0&&xr_kernel_data_address(m,357)==XR_KERNEL_DATA_BASE+0x400);
    CHECK(!xr_import_supported(156)&&!xr_import_supported(324));
    CHECK(load(m,xr_kernel_data_address(m,357)+0x28,4)==XR_KERNEL_DATA_BASE+0x428&&load(m,xr_kernel_data_address(m,357)+0x2c,4)==XR_KERNEL_DATA_BASE+0x428);
    CHECK(raw_tick(m,tick)!=0); /* init, before the first lazy read */
    uint32_t before=(uint32_t)load(m,tick,4);xr_sleep_ns(5000000);
    uint32_t after=(uint32_t)load(m,tick,4);CHECK(tick_forward(before,after)&&before!=after);
    uint32_t published=raw_tick(m,tick);xr_sleep_ns(5000000);
    uint32_t update=xr_kernel_data_update_clock(m);CHECK(tick_forward(published,update)&&published!=update&&raw_tick(m,tick)==update);
    uint32_t alias=(uint32_t)load(m,tick|0x80000000u,4);CHECK(tick_forward(update,alias));
    CHECK(tick_forward(alias,(uint32_t)load(m,tick+XR_RAM_BYTES,4)));
    uint64_t combined=load(m,tick,8);CHECK((uint32_t)combined!=0&&(combined>>32)==10000);
    uint8_t partial[6];CHECK(xr_memory_read(m,tick+2,partial,sizeof partial)&&partial[2]==0x10&&partial[3]==0x27&&partial[4]==0&&partial[5]==0);
    XrThread *reader=xr_thread_start_affinity(tick_reader,m,65536,16,OS_THREAD_ATTRIB_AFFINITY_CPU2);CHECK(reader!=NULL);
    uint64_t start=xr_monotonic_ns();while(xr_monotonic_ns()-start<UINT64_C(20000000))xr_kernel_data_update_clock(m);
    int code=1;if(reader)CHECK(xr_thread_join(&reader,&code)&&code==0);
    CHECK(load(m,xr_kernel_data_address(m,40),4)==3);
    CHECK(load(m,xr_kernel_data_address(m,157),4)==10000);
    uint32_t hw=xr_kernel_data_address(m,322);CHECK(load(m,hw,4)==0&&load(m,hw+4,1)==0xa1&&load(m,hw+5,1)==0xb1);
    CHECK(load(m,ver,2)==1&&load(m,ver+2,2)==0&&load(m,ver+4,2)==5849&&load(m,ver+6,2)==0);
    CHECK(load(m,xr_kernel_data_address(m,164),4)==0&&load(m,xr_kernel_data_address(m,356),4)==0);
    CHECK(xr_kernel_data_set_image_path(m,"D:\\contract.xbe"));
    CHECK(load(m,image,2)==15&&load(m,image+2,2)==16);
    uint32_t buf=(uint32_t)load(m,image+4,4);CHECK(!strcmp(xr_ram_span(m,buf,16),"D:\\contract.xbe"));
    CHECK(xr_pages_create(m,XR_KERNEL_DATA_BASE-4096,8192)==NULL);
    CHECK(xr_guest_store(m,0x2500,4,0x8000009c)&&xr_guest_store(m,0x2504,4,0x8000007f)&&xr_guest_store(m,0x2508,4,0x80000143));
    CHECK(!xr_thunks_bind(m,0x2500,3));CHECK(load(m,0x2500,4)==0x8000009c&&load(m,0x2504,4)==0x8000007f);
    uint8_t sample[16];memset(sample,0x5a,sizeof sample);
    CHECK(!xr_kernel_data_supply(m,323,sample,15)&&!xr_kernel_data_supply(m,16,sample,4));
    CHECK(xr_kernel_data_supply(m,323,sample,sizeof sample));
    CHECK(xr_thunks_bind(m,0x2500,3));
    CHECK(load(m,0x2500,4)==tick&&load(m,0x2504,4)==0xfe0001fc&&load(m,0x2508,4)==xr_kernel_data_address(m,323));
    CHECK(load(m,(uint32_t)load(m,0x2500,4),4)!=0);
    CHECK(xr_guest_store(m,0x2510,4,0x80000028)&&xr_thunks_bind(m,0x2510,1));
    CHECK(load(m,(uint32_t)load(m,0x2510,4),4)==3);
    CHECK(!memcmp(xr_ram_span(m,xr_kernel_data_address(m,323),16),sample,16));
}
static void key_file_tests(XrImports *r,const char *root){
    XrMemory *m=r->memory;char path[512];snprintf(path,sizeof path,"%s/xr-keys-contract.bin",root);
    const char *guest="T:\\xr-keys-contract.bin";
    /* No real key material: repeat arbitrary marker bytes in an isolated fixture. */
    uint8_t buf[48]={ 'X','R','K','1',2,0,0,0,0x45,0x01,16,0 };
    memset(buf+12,0x42,16);buf[28]=0x61;buf[29]=1;buf[30]=16;memset(buf+32,0x67,16);
    CHECK(xr_kernel_data_address(m,325)==0&&xr_kernel_data_address(m,353)==0);
    FILE *f=fopen(path,"wb");CHECK(f!=NULL);if(!f)return;
    CHECK(fwrite(buf,1,47,f)==47);CHECK(fclose(f)==0);
    CHECK(xr_kernel_data_load_keys_vfs(m,r->nt,guest)==XR_KEYS_INVALID);
    CHECK(xr_kernel_data_address(m,325)==0&&xr_kernel_data_address(m,353)==0);
    f=fopen(path,"wb");CHECK(f!=NULL);if(!f)return;CHECK(fwrite(buf,1,sizeof buf,f)==sizeof buf);CHECK(fclose(f)==0);
    CHECK(xr_kernel_data_load_keys_vfs(m,r->nt,guest)==XR_KEYS_OK);
    uint32_t sig=xr_kernel_data_address(m,325),lan=xr_kernel_data_address(m,353);
    CHECK(sig&&lan&&load(m,sig,4)==0x42424242&&load(m,lan,4)==0x67676767);
    /* Duplicate record, all-zero payload, trailing data and a default data ordinal. */
    buf[28]=0x45;f=fopen(path,"wb");CHECK(f!=NULL);if(!f)return;fwrite(buf,1,sizeof buf,f);fclose(f);
    CHECK(xr_kernel_data_load_keys_file(m,path)==XR_KEYS_INVALID&&load(m,sig,4)==0x42424242);
    buf[28]=0x61;memset(buf+32,0,16);f=fopen(path,"wb");CHECK(f!=NULL);if(!f)return;fwrite(buf,1,sizeof buf,f);fclose(f);
    CHECK(xr_kernel_data_load_keys_file(m,path)==XR_KEYS_INVALID&&load(m,lan,4)==0x67676767);
    memset(buf+32,0x67,16);f=fopen(path,"wb");CHECK(f!=NULL);if(!f)return;fwrite(buf,1,sizeof buf,f);fputc(0,f);fclose(f);
    CHECK(xr_kernel_data_load_keys_file(m,path)==XR_KEYS_INVALID);
    buf[8]=16;buf[9]=0;f=fopen(path,"wb");CHECK(f!=NULL);if(!f)return;fwrite(buf,1,sizeof buf,f);fclose(f);
    CHECK(xr_kernel_data_load_keys_file(m,path)==XR_KEYS_INVALID);
    CHECK(remove(path)==0);CHECK(xr_kernel_data_load_keys_file(m,path)==XR_KEYS_ABSENT);
    CHECK(xr_kernel_data_load_keys_vfs(m,r->nt,"T:\\..\\keys.bin")==XR_KEYS_INVALID);
}
static void reference_tests(XrImports *r){
    XrMemory *m=r->memory;uint32_t et=xr_kernel_data_type(m,16),ft=xr_kernel_data_type(m,71),out=0x6800;
    CHECK(et&&ft&&et!=ft&&load(m,xr_kernel_data_address(m,16),4)==et&&load(m,xr_kernel_data_address(m,71),4)==ft);
    XrHandle h=0,dup=0;CHECK(xr_nt_create_event(r->nt,false,false,&h)==0);CHECK(xr_nt_duplicate(r->nt,h,2,&dup)==0);
    CHECK(call(r,246,3,(uint32_t[]){h,ft,out})==XR_NT_OBJECT_TYPE_MISMATCH&&load(m,out,4)==0);
    CHECK(call(r,246,3,(uint32_t[]){h,et,out})==0);uint32_t obj=(uint32_t)load(m,out,4);
    CHECK(obj>=XR_KERNEL_DATA_BASE+XR_OBJECT_REGION_OFFSET&&load(m,obj,1)==1&&load(m,obj+2,1)==4&&load(m,obj+4,4)==0);
    CHECK(call(r,246,3,(uint32_t[]){dup,et,out})==0&&load(m,out,4)==obj);
    CHECK(call(r,248,1,(uint32_t[]){obj})==0);
    XrGuestThread thread={.memory=m,.frame={.esp=0x1000,.edx=0xaabbccdd},.ecx=obj};
    CHECK(xr_icall(NULL,r,&thread,0xfe000000u+251*4)&&thread.frame.eax==0&&thread.frame.esp==0x1000&&thread.frame.edx==0xaabbccdd);
    CHECK(xr_nt_close(r->nt,h)==0&&xr_nt_close(r->nt,dup)==0);
    CHECK(call(r,246,3,(uint32_t[]){h,et,out})==XR_NT_INVALID_HANDLE);
    CHECK(call(r,145,3,(uint32_t[]){obj,0,0})==0&&load(m,obj+4,4)==1);
    int64_t zero=0;CHECK(xr_ke_wait_for_single_object(r->nt,obj,&zero)==0&&load(m,obj+4,4)==0);
    CHECK(xr_ke_wait_for_single_object(r->nt,obj,&zero)==XR_NT_TIMEOUT);
    for(unsigned i=0;i<4;i++)CHECK(xr_icall(NULL,r,&thread,0xfe000000u+250*4)&&thread.frame.eax==0&&thread.frame.esp==0x1000);
    CHECK(load(m,obj,8)==0&&xr_ke_wait_for_single_object(r->nt,obj,&zero)==XR_NT_INVALID_HANDLE);
    CHECK(xr_icall(NULL,r,&thread,0xfe000000u+250*4)&&thread.frame.eax==XR_NT_INVALID_HANDLE);
    CHECK(call(r,248,1,(uint32_t[]){obj})==XR_NT_INVALID_HANDLE);
    CHECK(xr_nt_create_event(r->nt,true,false,&h)==0&&call(r,246,3,(uint32_t[]){h,0,out})==0);
    uint32_t fresh=(uint32_t)load(m,out,4);CHECK(fresh>obj);
    CHECK(xr_nt_dereference_object(r->nt,m,fresh)==0&&xr_nt_close(r->nt,h)==0);
    const uint32_t ts=0x6840, val=0x6850, len=0x6860;
    CHECK(call(r,24,5,(uint32_t[]){7,ts,val,4,len})==0&&load(m,ts,4)==4&&load(m,val,4)==1&&load(m,len,4)==4);
    CHECK(xr_guest_store(m,val,4,0xaabbccdd));CHECK(call(r,24,5,(uint32_t[]){8,ts,val,3,len})==XR_NT_BUFFER_TOO_SMALL&&load(m,val,4)==0xaabbccdd);
    CHECK(call(r,24,5,(uint32_t[]){0xff,ts,val,4,len})==XR_NT_NAME_NOT_FOUND&&load(m,val,4)==0xaabbccdd);
    CHECK(call(r,24,5,(uint32_t[]){7,0xffffffff,val,4,len})==XR_NT_INVALID_PARAMETER);
    CHECK(xr_guest_store(m,val,4,0xaabbccdd));
    CHECK(call(r,24,5,(uint32_t[]){0x0a,ts,val,4,len})==0&&load(m,ts,4)==4&&load(m,val,4)==0&&load(m,len,4)==4);
    CHECK(xr_guest_store(m,val,4,0xaabbccdd));
    CHECK(call(r,24,5,(uint32_t[]){0x0a,ts,val,3,len})==XR_NT_BUFFER_TOO_SMALL&&load(m,len,4)==4&&load(m,val,4)==0xaabbccdd);
    const uint32_t factory[]={0x00400100,1};
    for(unsigned i=0;i<2;i++){
        CHECK(xr_guest_store(m,val,4,0xaabbccdd));
        CHECK(call(r,24,5,(uint32_t[]){0x103+i,ts,val,4,len})==0&&load(m,ts,4)==4&&load(m,val,4)==factory[i]&&load(m,len,4)==4);
        const uint8_t *bytes=xr_ram_span(m,val,4);
        CHECK(bytes&&bytes[0]==(factory[i]&255)&&bytes[1]==((factory[i]>>8)&255)&&bytes[2]==((factory[i]>>16)&255)&&bytes[3]==(factory[i]>>24));
        CHECK(call(r,24,5,(uint32_t[]){0x103+i,0,val,4,0})==0&&load(m,val,4)==factory[i]);
        CHECK(xr_guest_store(m,val,4,0xaabbccdd));
        CHECK(call(r,24,5,(uint32_t[]){0x103+i,ts,val,3,len})==XR_NT_BUFFER_TOO_SMALL&&load(m,len,4)==4&&load(m,val,4)==0xaabbccdd);
        CHECK(call(r,24,5,(uint32_t[]){0x103+i,ts,0xffffffff,4,len})==XR_NT_INVALID_PARAMETER);
    }
    CHECK(call(r,24,5,(uint32_t[]){0x105,ts,val,4,len})==XR_NT_NAME_NOT_FOUND);
    const uint8_t mac[]={2,0,0,0,0,1};
    CHECK(call(r,24,5,(uint32_t[]){0x101,ts,val,6,len})==0&&load(m,ts,4)==3&&load(m,len,4)==6&&!memcmp(xr_ram_span(m,val,6),mac,6));
    CHECK(call(r,24,5,(uint32_t[]){0x101,ts,val,5,len})==XR_NT_BUFFER_TOO_SMALL&&load(m,len,4)==6);

    uint32_t pool=call(r,14,1,(uint32_t[]){19});CHECK(pool&&call(r,23,1,(uint32_t[]){pool})==19&&call(r,17,1,(uint32_t[]){pool})==0);
}
static void link_tests(XrImports *r){
    XrMemory *m=r->memory;const char *name="\\??\\X:",*target="D:\\virtual",*alias="\\DosDevices\\x:";
    CHECK(xr_memory_write(m,0x6900,name,strlen(name)));string_desc(m,0x6940,0x6900,strlen(name),strlen(name));
    CHECK(xr_memory_write(m,0x6980,target,strlen(target)));string_desc(m,0x69c0,0x6980,strlen(target),strlen(target));
    CHECK(call(r,67,2,(uint32_t[]){0x6940,0x69c0})==0);
    CHECK(call(r,67,2,(uint32_t[]){0x6940,0x69c0})==XR_NT_NAME_COLLISION);
    char p[1024],q[1024];CHECK(xr_nt_path(r->nt,"X:\\sample.txt",p,sizeof p,false)==0&&xr_nt_path(r->nt,"D:\\virtual\\sample.txt",q,sizeof q,false)==0&&!strcmp(p,q));
    CHECK(xr_nt_path(r->nt,"X:\\sample.txt",p,sizeof p,true)==XR_NT_ACCESS_DENIED);
    CHECK(xr_nt_path(r->nt,"X:\\..\\secret",p,sizeof p,false)==XR_NT_ACCESS_DENIED);
    CHECK(xr_nt_link_create(r->nt,"Y:","X:\\other")==XR_NT_INVALID_PARAMETER);
    CHECK(xr_nt_link_create(r->nt,"D:","T:\\other")==XR_NT_INVALID_PARAMETER);
    CHECK(xr_memory_write(m,0x6a00,alias,strlen(alias)));string_desc(m,0x6a40,0x6a00,strlen(alias),strlen(alias));
    CHECK(xr_guest_store(m,0x6a50,4,0)&&xr_guest_store(m,0x6a54,4,0x6a40)&&xr_guest_store(m,0x6a58,4,0));
    CHECK(call(r,203,2,(uint32_t[]){0x6a60,0x6a50})==0);uint32_t h=(uint32_t)load(m,0x6a60,4);CHECK(h);
    string_desc(m,0x6a70,0x6b00,0,2);CHECK(call(r,215,3,(uint32_t[]){h,0x6a70,0x6a80})==XR_NT_BUFFER_TOO_SMALL&&load(m,0x6a80,4)==strlen(target)&&load(m,0x6a70,2)==0);
    string_desc(m,0x6a70,0x6b00,0,100);CHECK(call(r,215,3,(uint32_t[]){h,0x6a70,0x6a80})==0&&load(m,0x6a70,2)==strlen(target)&&!strcmp(xr_ram_span(m,0x6b00,100),target));
    CHECK(call(r,69,1,(uint32_t[]){0x6a40})==0);
    CHECK(xr_nt_path(r->nt,"X:\\file",p,sizeof p,false)==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,203,2,(uint32_t[]){0x6a60,0x6a50})==XR_NT_NAME_NOT_FOUND);
    CHECK(call(r,215,3,(uint32_t[]){h,0x6a70,0x6a80})==0);
    int64_t zero=0;CHECK(xr_nt_wait(r->nt,h,&zero)==XR_NT_INVALID_HANDLE);
    CHECK(xr_nt_close(r->nt,h)==0);CHECK(call(r,215,3,(uint32_t[]){h,0x6a70,0x6a80})==XR_NT_INVALID_HANDLE);
}
static void namespace_tests(XrImports *r){
    XrMemory *m=r->memory;char a[1024],b[1024];
    CHECK(xr_nt_path(r->nt,"\\Device\\Harddisk0\\PaRtItIoN1\\",a,sizeof a,true)==0&&xr_nt_path(r->nt,"U:\\",b,sizeof b,true)==0&&!strcmp(a,b));
    for(unsigned i=2;i<=5;i++){
        char path[100];snprintf(path,sizeof path,"\\Device\\Harddisk0\\partition%u\\cache",i);
        CHECK(xr_nt_path(r->nt,path,a,sizeof a,true)==0&&xr_nt_path(r->nt,"Z:\\cache",b,sizeof b,true)==0&&!strcmp(a,b));
    }
    CHECK(xr_nt_path(r->nt,"\\Device\\Harddisk0\\partition10\\",a,sizeof a,false)==XR_NT_INVALID_PARAMETER);
    CHECK(xr_nt_path(r->nt,"\\Device\\Harddisk0\\partition1\\..\\escape",a,sizeof a,true)==XR_NT_ACCESS_DENIED);
    CHECK(xr_nt_path(r->nt,"\\Device\\CdRom0\\file",a,sizeof a,true)==XR_NT_ACCESS_DENIED);
    uint32_t attrs=0x6a50,desc=0x6a40,buf=0x6a00,out=0x6a60,io=0x6a90;
    const char *name="\\Device\\Harddisk0\\partition1\\";
    CHECK(xr_memory_write(m,buf,name,strlen(name)));string_desc(m,desc,buf,strlen(name),strlen(name));
    CHECK(xr_guest_store(m,attrs,4,0)&&xr_guest_store(m,attrs+4,4,desc));
    CHECK(call(r,202,6,(uint32_t[]){out,0x00100001,attrs,io,3,0x21})==0&&load(m,io,4)==0);
    uint32_t h=load(m,out,4);CHECK(h!=0&&xr_nt_close(r->nt,h)==0);
    CHECK(call(r,202,6,(uint32_t[]){out,0xc0000000,attrs,io,3,0x20})==0);
    h=load(m,out,4);CHECK(h!=0&&xr_nt_close(r->nt,h)==0);
    /* A real object-directory handle can be used as the relative namespace. */
    CHECK(xr_guest_store(m,attrs,4,0xfffffffd)&&xr_guest_store(m,attrs+4,4,0));
    CHECK(call(r,201,3,(uint32_t[]){out,1,attrs})==0);uint32_t dir=load(m,out,4);CHECK(dir);
    name="U:";CHECK(xr_memory_write(m,buf,name,2));string_desc(m,desc,buf,2,2);
    CHECK(xr_guest_store(m,attrs,4,dir)&&xr_guest_store(m,attrs+4,4,desc));
    CHECK(call(r,203,2,(uint32_t[]){out,attrs})==0);h=load(m,out,4);
    string_desc(m,0x6a70,0x6b00,0,100);CHECK(h&&call(r,215,3,(uint32_t[]){h,0x6a70,0x6a80})==0&&!strcmp(xr_ram_span(m,0x6b00,100),"\\Device\\Harddisk0\\partition1"));
    CHECK(xr_nt_close(r->nt,h)==0&&xr_nt_close(r->nt,dir)==0);
    CHECK(xr_guest_store(m,attrs,4,0xfffffffd)&&xr_guest_store(m,attrs+4,4,0));
    CHECK(call(r,201,3,(uint32_t[]){out,1,attrs})==0);dir=load(m,out,4);CHECK(dir&&xr_nt_close(r->nt,dir)==0);
    /* Existing file opened by relative root, with real sharing conflict. */
    XrHandle file=0;CHECK(xr_nt_create_file(r->nt,"U:\\xr-namespace-contract.tmp",3,XR_FILE_OVERWRITE_IF,&file)==0&&xr_nt_close(r->nt,file)==0);
    name="U:\\xr-namespace-contract.tmp";CHECK(xr_memory_write(m,buf,name,strlen(name)));string_desc(m,desc,buf,strlen(name),strlen(name));
    CHECK(xr_guest_store(m,attrs,4,0xfffffffe)&&xr_guest_store(m,attrs+4,4,desc));
    CHECK(call(r,202,6,(uint32_t[]){out,0xc0000000,attrs,io,0,0x60})==0);h=load(m,out,4);CHECK(h);
    CHECK(call(r,202,6,(uint32_t[]){out,0x80000000,attrs,io,3,0x60})==XR_NT_SHARING_VIOLATION);
    size_t written=0;CHECK(xr_nt_write_file(r->nt,h,"abc",3,NULL,&written)==0&&written==3);
    CHECK(xr_nt_delete_file(r->nt,name)==XR_NT_SHARING_VIOLATION&&xr_nt_close(r->nt,h)==0);
    CHECK(xr_nt_delete_file(r->nt,name)==0);
    name="u:\\";CHECK(xr_memory_write(m,buf,name,strlen(name)));string_desc(m,desc,buf,strlen(name),strlen(name));
    CHECK(xr_guest_store(m,attrs,4,0xfffffffd)&&call(r,202,6,(uint32_t[]){out,0x00100001,attrs,io,3,0x00800021})==0);
    h=load(m,out,4);CHECK(h&&xr_nt_close(r->nt,h)==0);
    CHECK(xr_guest_store(m,attrs,4,0x12345678));
    CHECK(call(r,202,6,(uint32_t[]){out,0x80000000,attrs,io,3,0x60})==XR_NT_INVALID_HANDLE);
}
static void backup_root_tests(XrImports *r,const char *root){
    /* Use distinct, independently owned nonexistent directories. */
    XrMemory *m=r->memory;char dirs[4][512];struct stat st;
    for(unsigned i=0;i<4;i++){
        snprintf(dirs[i],sizeof dirs[i],"%s/xr-backup-root-contract-%u",root,i);
        /* Never remove nonempty directories or anything outside this fixture. */
        CHECK(rmdir(dirs[i])==0||errno==ENOENT);
        CHECK(stat(dirs[i],&st)!=0);
    }
    XrMounts mounts={dirs[0],dirs[1],dirs[2],dirs[3]};XrNt *nt=xr_nt_create(&mounts);
    CHECK(nt);if(!nt)return;
    XrImports tmp={m,nt,r->pages};uint32_t attrs=0x6a50,desc=0x6a40,buf=0x6a00,out=0x6a60,io=0x6a90;
    CHECK(xr_guest_store(m,attrs,4,0)&&xr_guest_store(m,attrs+4,4,desc));
    const char *paths[]={"\\Device\\Harddisk0\\partition1\\","T:\\","\\Device\\Harddisk0\\PARTITION5","Z:\\","\\Device\\CdRom0\\","U:\\missing-child","U:\\..\\escape"};
    for(unsigned i=0;i<7;i++){
        const char *name=paths[i];
        CHECK(xr_memory_write(m,buf,name,strlen(name)));string_desc(m,desc,buf,strlen(name),strlen(name));
        const uint32_t desired=0x00100001u;
        if(i<4){
            /* Both ordinals, explicit directory and inferred kind. */
            uint32_t opts=i==1?0x00800020u:0x00800021u;
            uint32_t status=i==2?call(&tmp,190,9,(uint32_t[]){out,desired,attrs,io,0,0,3,XR_FILE_OPEN,opts}):call(&tmp,202,6,(uint32_t[]){out,desired,attrs,io,3,opts});
            CHECK(status==0&&load(m,io,4)==0&&load(m,io+4,4)==1);
            uint32_t h=load(m,out,4);XrFileAttributes info;
            CHECK(h&&xr_nt_handle_attributes(nt,h,&info)==0&&(info.attributes&0x10));
            CHECK(xr_nt_close(nt,h)==0);
            CHECK(stat(dirs[i==0?2:i==1?1:3],&st)==0&&S_ISDIR(st.st_mode));
        }else{
            uint32_t expected=i==6?XR_NT_ACCESS_DENIED:XR_NT_NAME_NOT_FOUND;
            CHECK(call(&tmp,202,6,(uint32_t[]){out,desired,attrs,io,3,0x00800021})==expected);
        }
    }
    CHECK(stat(dirs[0],&st)!=0); /* no CD creation */
    char child[1024];snprintf(child,sizeof child,"%s/missing-child",dirs[2]);CHECK(stat(child,&st)!=0);
    const char *name="U:\\";CHECK(xr_memory_write(m,buf,name,strlen(name)));string_desc(m,desc,buf,strlen(name),strlen(name));
    CHECK(call(&tmp,202,6,(uint32_t[]){out,0xc0000000,attrs,io,3,0x00800825})==0);
    uint32_t h=load(m,out,4);CHECK(h&&xr_nt_close(nt,h)==0);
    /* Backup intent is not permission escalation, deletion or async IO. */
    const uint32_t bad[]={0x00801021,0x00800061,0x00800031,0x80800021};
    for(unsigned i=0;i<sizeof bad/sizeof bad[0];i++)CHECK(call(&tmp,202,6,(uint32_t[]){out,0x00100001,attrs,io,3,bad[i]})==XR_NT_NOT_SUPPORTED);
    CHECK(call(&tmp,190,9,(uint32_t[]){out,0x00100001,attrs,io,0,0,3,XR_FILE_CREATE,0x00800021})==XR_NT_NAME_COLLISION);
    name="D:\\";CHECK(xr_memory_write(m,buf,name,strlen(name)));string_desc(m,desc,buf,strlen(name),strlen(name));
    CHECK(call(&tmp,202,6,(uint32_t[]){out,0xc0000000,attrs,io,3,0x00800021})==XR_NT_ACCESS_DENIED);
    CHECK(stat(dirs[0],&st)!=0);
    xr_nt_destroy(nt);
    for(unsigned i=1;i<4;i++)CHECK(rmdir(dirs[i])==0);
}
/* Guest NtCreateFile ABI: 9 DWORDs, including the directory disposition.
 * Verify both IOSB words and that failures leave the output handle intact. */
static uint32_t directory_call(XrImports *r,const char *name,uint32_t attrs_value,uint32_t disposition,uint32_t options,uint32_t share,uint32_t expected,uint32_t info){
    XrMemory *m=r->memory;uint32_t attrs=0x6a50,desc=0x6a40,buf=0x6a00,out=0x6a60,io=0x6a90;
    CHECK(xr_memory_write(m,buf,name,strlen(name)));string_desc(m,desc,buf,strlen(name),strlen(name));
    CHECK(xr_guest_store(m,attrs,4,0)&&xr_guest_store(m,attrs+4,4,desc)&&xr_guest_store(m,attrs+8,4,0));
    CHECK(xr_guest_store(m,out,4,0xdeadbeef)&&xr_guest_store(m,io,8,UINT64_C(0xdeadbeefdeadbeef)));
    uint32_t status=call(r,190,9,(uint32_t[]){out,0x00100001,attrs,io,0,attrs_value,share,disposition,options});
    if(status!=expected&&report)fprintf(report,"directory=%s disp=%u status=%08x expected=%08x\n",name,disposition,status,expected);
    CHECK(status==expected&&load(m,io,4)==expected&&load(m,io+4,4)==info);
    uint32_t h=load(m,out,4);
    if(status){CHECK(h==0xdeadbeef);return 0;}
    XrFileAttributes state;CHECK(h&&xr_nt_handle_attributes(r->nt,h,&state)==0&&(state.attributes&0x10));
    return h;
}
static void directory_create_tests(XrImports *r,const char *root){
    char base[512],dirs[4][640],host[1024];struct stat st;
    snprintf(base,sizeof base,"%s/xr-dir-create-contract-%llx",root,(unsigned long long)xr_monotonic_ns());
    CHECK(mkdir(base,0777)==0);
    for(unsigned i=0;i<4;i++)snprintf(dirs[i],sizeof dirs[i],"%s/%c",base,"DTUZ"[i]);
    CHECK(mkdir(dirs[0],0777)==0);
    XrMounts mounts={dirs[0],dirs[1],dirs[2],dirs[3]};XrNt *nt=xr_nt_create(&mounts);
    CHECK(nt);if(!nt)return;
    XrImports tmp={r->memory,nt,r->pages};uint32_t opts=0x00004021, h;
    const char *tdata="\\Device\\Harddisk0\\partition1\\TDATA",*udata="\\Device\\Harddisk0\\partition1\\UDATA";
    /* Neither U nor T nor Z exists yet. Creation provisions just U first. */
    h=directory_call(&tmp,tdata,0x80,XR_FILE_OPEN_IF,opts,3,0,XR_FILE_CREATED);
    /* A free-space query handle is a real directory and supports class 3. */
    CHECK(h&&call(&tmp,218,5,(uint32_t[]){h,0x5000,0x5100,24,3})==0);
    CHECK(load(r->memory,0x5000,4)==0&&load(r->memory,0x5004,4)==24);
    uint64_t total=load(r->memory,0x5100,8),available=load(r->memory,0x5108,8);
    CHECK(total>0&&available<=total&&load(r->memory,0x5114,4)==512);
    CHECK(available>50000&&load(r->memory,0x5110,4)==32);
    CHECK(call(&tmp,218,5,(uint32_t[]){h,0x5000,0x5100,32,7})==0&&load(r->memory,0x5004,4)==32);
    uint64_t actual=load(r->memory,0x5110,8),caller=load(r->memory,0x5108,8);
    CHECK(caller>50000&&caller<=actual&&actual<=load(r->memory,0x5100,8)&&load(r->memory,0x5118,4)==32&&load(r->memory,0x511c,4)==512);
    CHECK(call(&tmp,218,5,(uint32_t[]){h,0x5000,0x5100,24,7})==XR_NT_BUFFER_TOO_SMALL);
    CHECK(call(&tmp,211,5,(uint32_t[]){h,0x5000,0x5100,24,5})==0&&load(r->memory,0x5115,1)==1&&load(r->memory,0x5108,8)==0);
    if(report)fprintf(report,"u_volume_free_blocks=%llu actual=%llu total=%llu block_bytes=16384\n",(unsigned long long)caller,(unsigned long long)actual,(unsigned long long)total);
    CHECK(h&&xr_nt_close(nt,h)==0);
    h=directory_call(&tmp,tdata,0x10,XR_FILE_OPEN_IF,opts,3,0,XR_FILE_OPENED);CHECK(h&&xr_nt_close(nt,h)==0);
    if(report)fprintf(report,"tdir_free_space_options=00004021 total_nonzero=%u available_valid=%u\n",(unsigned)(total>0),(unsigned)(available<=total));
    /* Each newly accepted bit, a combined mask, and the already supported
     * alertable synchronous mode, through BOTH guest ordinals. */
    const uint32_t hint_opts[]={0x23,0x29,0xa1,0x221,0x4021,0x200021,0xa04aafu,0x11};
    for(unsigned i=0;i<sizeof hint_opts/sizeof hint_opts[0];i++){
        h=directory_call(&tmp,tdata,0x80,XR_FILE_OPEN_IF,hint_opts[i],3,0,XR_FILE_OPENED);
        CHECK(h&&xr_nt_close(nt,h)==0);
        CHECK(call(&tmp,202,6,(uint32_t[]){0x6a60,0x00100001,0x6a50,0x6a90,3,hint_opts[i]})==0&&load(r->memory,0x6a90,4)==0&&load(r->memory,0x6a94,4)==XR_FILE_OPENED);
        h=load(r->memory,0x6a60,4);CHECK(h&&xr_nt_handle_attributes(nt,h,&(XrFileAttributes){0})==0&&xr_nt_close(nt,h)==0);
    }
    directory_call(&tmp,tdata,0x80,XR_FILE_CREATE,opts,3,XR_NT_NAME_COLLISION,0);
    h=directory_call(&tmp,udata,0x10,XR_FILE_CREATE,1,3,0,XR_FILE_CREATED);CHECK(h&&xr_nt_close(nt,h)==0);
    h=directory_call(&tmp,udata,0x80,XR_FILE_OPEN,0x21,3,0,XR_FILE_OPENED);CHECK(h&&xr_nt_close(nt,h)==0);
    const char *child="U:\\UDATA\\xr-child";
    h=directory_call(&tmp,child,0x80,XR_FILE_OPEN_IF,0x21,0,0,XR_FILE_CREATED);
    directory_call(&tmp,child,0x80,XR_FILE_OPEN_IF,0x21,3,XR_NT_SHARING_VIOLATION,0);
    CHECK(h&&xr_nt_close(nt,h)==0);
    CHECK(xr_nt_link_create(nt,"T:",tdata)==0);
    h=directory_call(&tmp,"T:\\xr-title",0x10,XR_FILE_CREATE,0x21,3,0,XR_FILE_CREATED);CHECK(h&&xr_nt_close(nt,h)==0);
    CHECK(xr_nt_link_delete(nt,"T:")==0);
    h=directory_call(&tmp,"T:\\xr-local",0x10,XR_FILE_OPEN_IF,0x21,3,0,XR_FILE_CREATED);CHECK(h&&xr_nt_close(nt,h)==0);
    h=directory_call(&tmp,"\\Device\\Harddisk0\\Partition5\\xr-cache",0x10,XR_FILE_CREATE,0x21,3,0,XR_FILE_CREATED);CHECK(h&&xr_nt_close(nt,h)==0);
    directory_call(&tmp,"D:\\xr-denied",0x80,XR_FILE_OPEN_IF,opts,3,XR_NT_ACCESS_DENIED,0);
    directory_call(&tmp,"D:\\xr-denied",0x80,XR_FILE_OPEN_IF,0xa04aafu,3,XR_NT_ACCESS_DENIED,0);
    CHECK(call(&tmp,202,6,(uint32_t[]){0x6a60,0xc0000000,0x6a50,0x6a90,3,0xa04aafu})==XR_NT_ACCESS_DENIED);
    directory_call(&tmp,"U:\\no-delete-on-close",0x80,XR_FILE_OPEN_IF,0x5021,3,XR_NT_NOT_SUPPORTED,0);
    directory_call(&tmp,"U:\\..\\xr-escape",0x80,XR_FILE_CREATE,opts,3,XR_NT_ACCESS_DENIED,0);
    directory_call(&tmp,"U:\\missing\\leaf",0x80,XR_FILE_CREATE,opts,3,XR_NT_PATH_NOT_FOUND,0);
    directory_call(&tmp,"U:\\no-open-create",0x80,XR_FILE_OPEN,opts,3,XR_NT_NAME_NOT_FOUND,0);
    directory_call(&tmp,"U:\\no-regular-create",0x80,XR_FILE_CREATE,0x1060,3,XR_NT_NOT_SUPPORTED,0);
    directory_call(&tmp,"U:\\no-overwrite",0x80,XR_FILE_OVERWRITE,opts,3,XR_NT_NOT_SUPPORTED,0);
    XrHandle regular=0;CHECK(xr_nt_create_file(nt,"U:\\regular.bin",3,XR_FILE_CREATE,&regular)==0&&xr_nt_close(nt,regular)==0);
    /* NON_DIRECTORY_FILE remains a type selector, even with all hints. */
    const char *file_name="U:\\regular.bin";
    CHECK(xr_memory_write(r->memory,0x6a00,file_name,strlen(file_name)));string_desc(r->memory,0x6a40,0x6a00,strlen(file_name),strlen(file_name));
    for(unsigned i=0;i<2;i++){
        uint32_t file_opts=0xa04aeeu;
        uint32_t status=i?call(&tmp,202,6,(uint32_t[]){0x6a60,0x00100001,0x6a50,0x6a90,3,file_opts}):call(&tmp,190,9,(uint32_t[]){0x6a60,0x00100001,0x6a50,0x6a90,0,0x80,3,XR_FILE_OPEN,file_opts});
        CHECK(status==0&&load(r->memory,0x6a90,4)==0&&load(r->memory,0x6a94,4)==XR_FILE_OPENED);
        h=load(r->memory,0x6a60,4);XrFileAttributes file_attrs;CHECK(h&&xr_nt_handle_attributes(nt,h,&file_attrs)==0&&!(file_attrs.attributes&0x10)&&xr_nt_close(nt,h)==0);
    }
    directory_call(&tmp,"U:\\regular.bin",0x80,XR_FILE_OPEN_IF,opts,3,XR_NT_NOT_A_DIRECTORY,0);
    directory_call(&tmp,"U:\\regular.bin",0x80,XR_FILE_CREATE,opts,3,XR_NT_NAME_COLLISION,0);
    CHECK(xr_nt_delete_file(nt,"U:\\regular.bin")==0);
    /* Verify real host leaf creation, and absence of forbidden side effects. */
    const char *made[]={"U/TDATA/xr-title","U/UDATA/xr-child","U/TDATA","U/UDATA","T/xr-local","Z/xr-cache"};
    for(unsigned i=0;i<sizeof made/sizeof made[0];i++){
        snprintf(host,sizeof host,"%s/%s",base,made[i]);CHECK(stat(host,&st)==0&&S_ISDIR(st.st_mode));CHECK(rmdir(host)==0);
    }
    const char *absent[]={"D/xr-denied","U/missing","U/no-open-create","U/no-regular-create","U/no-overwrite","U/no-delete-on-close","xr-escape"};
    for(unsigned i=0;i<sizeof absent/sizeof absent[0];i++){snprintf(host,sizeof host,"%s/%s",base,absent[i]);CHECK(stat(host,&st)!=0);}
    xr_nt_destroy(nt);
    for(unsigned i=0;i<4;i++)CHECK(rmdir(dirs[i])==0);
    CHECK(rmdir(base)==0);
}
/* Original byte fixture, not metadata from a production title. Exercise
 * the complete nine-argument guest ABI and real SD file contents. */
static uint32_t regular_call(XrImports *r,const char *name,uint32_t desired,uint32_t attributes,uint32_t share,uint32_t disposition,uint32_t options,uint32_t expected,uint32_t information){
    XrMemory *m=r->memory;uint32_t attrs=0x6a50,desc=0x6a40,buf=0x6a00,out=0x6a60,io=0x6a90;
    CHECK(xr_memory_write(m,buf,name,strlen(name)));string_desc(m,desc,buf,strlen(name),strlen(name));
    CHECK(xr_guest_store(m,attrs,4,0)&&xr_guest_store(m,attrs+4,4,desc)&&xr_guest_store(m,attrs+8,4,0));
    CHECK(xr_guest_store(m,out,4,0xdeadbeef)&&xr_guest_store(m,io,8,UINT64_C(0xdeadbeefdeadbeef)));
    uint32_t status=call(r,190,9,(uint32_t[]){out,desired,attrs,io,0,attributes,share,disposition,options});
    if(status!=expected&&report)fprintf(report,"regular=%s disp=%u status=%08x expected=%08x\n",name,disposition,status,expected);
    CHECK(status==expected&&load(m,io,4)==expected&&load(m,io+4,4)==information);
    uint32_t h=load(m,out,4);
    if(status){CHECK(h==0xdeadbeef);return 0;}
    XrFileAttributes state;CHECK(h&&xr_nt_handle_attributes(r->nt,h,&state)==0&&!(state.attributes&0x10));
    return h;
}
static void regular_size(XrImports *r,uint32_t h,uint32_t expected){
    XrFileInfo info;CHECK(h&&xr_nt_file_info(r->nt,h,&info)==0&&info.size==expected);
}
static void regular_write(XrImports *r,uint32_t h,const char *bytes,unsigned size){
    CHECK(xr_memory_write(r->memory,0x5800,bytes,size));
    CHECK(h&&call(r,236,8,(uint32_t[]){h,0,0,0,0x5000,0x5800,size,0})==0&&load(r->memory,0x5000,4)==0&&load(r->memory,0x5004,4)==size);
}
static void regular_read(XrImports *r,uint32_t h,const char *bytes,unsigned size){
    CHECK(xr_guest_store(r->memory,0x5200,8,0));
    CHECK(h&&call(r,219,8,(uint32_t[]){h,0,0,0,0x5000,0x5900,size,0x5200})==0&&load(r->memory,0x5004,4)==size&&!memcmp(xr_ram_span(r->memory,0x5900,size),bytes,size));
}
static void regular_create_tests(XrImports *r,const char *root){
    char base[512],dirs[4][640],host[1024];struct stat st;
    snprintf(base,sizeof base,"%s/xr-file-create-contract-%llx",root,(unsigned long long)xr_monotonic_ns());
    CHECK(mkdir(base,0777)==0);
    for(unsigned i=0;i<4;i++)snprintf(dirs[i],sizeof dirs[i],"%s/%c",base,"DTUZ"[i]);
    CHECK(mkdir(dirs[0],0777)==0);
    XrMounts mounts={dirs[0],dirs[1],dirs[2],dirs[3]};XrNt *nt=xr_nt_create(&mounts);
    CHECK(nt);if(!nt)return;
    XrImports tmp={r->memory,nt,r->pages};uint32_t h,other;
    const char *udata="\\Device\\Harddisk0\\partition1\\UDATA",*sub="U:\\UDATA\\xr-contract",*path="\\Device\\Harddisk0\\partition1\\UDATA\\xr-contract\\TitleMeta.xbx";
    uint32_t rw=0xc0100000u,wo=0x40100000u,ro=0x80100000u;
    h=directory_call(&tmp,udata,0x10,XR_FILE_OPEN_IF,0x21,3,0,XR_FILE_CREATED);CHECK(h&&xr_nt_close(nt,h)==0);
    h=directory_call(&tmp,sub,0x10,XR_FILE_OPEN_IF,0x21,3,0,XR_FILE_CREATED);CHECK(h&&xr_nt_close(nt,h)==0);
    regular_call(&tmp,path,ro,0x80,3,XR_FILE_OPEN,0x22,XR_NT_NAME_NOT_FOUND,0);
    regular_call(&tmp,path,rw,0x80,3,XR_FILE_OVERWRITE,0x22,XR_NT_NAME_NOT_FOUND,0);
    /* Exact access/attributes/share/disposition/options tuple in the log.
     * No DIRECTORY_FILE or NON_DIRECTORY_FILE, so infer an ordinary leaf. */
    h=regular_call(&tmp,path,wo,0x4,1,XR_FILE_OPEN_IF,0x22,0,XR_FILE_CREATED);
    regular_size(&tmp,h,0);regular_write(&tmp,h,"fixture-A",9);regular_size(&tmp,h,9);
    CHECK(call(&tmp,219,8,(uint32_t[]){h,0,0,0,0x5000,0x5900,1,0})==XR_NT_ACCESS_DENIED);
    regular_call(&tmp,path,rw,0x4,3,XR_FILE_OVERWRITE,0x22,XR_NT_SHARING_VIOLATION,0);
    CHECK(h&&call(&tmp,198,2,(uint32_t[]){h,0x5000})==0&&call(&tmp,187,1,(uint32_t[]){h})==0);
    /* OPEN_IF, including the original write-only request, must preserve data. */
    h=regular_call(&tmp,path,wo,0x4,1,XR_FILE_OPEN_IF,0x22,0,XR_FILE_OPENED);
    regular_size(&tmp,h,9);CHECK(h&&xr_nt_close(nt,h)==0);
    h=regular_call(&tmp,path,ro,0x2,3,XR_FILE_OPEN,0x60,0,XR_FILE_OPENED);
    regular_read(&tmp,h,"fixture-A",9);
    CHECK(call(&tmp,236,8,(uint32_t[]){h,0,0,0,0x5000,0x5800,1,0})==XR_NT_ACCESS_DENIED);
    CHECK(h&&xr_nt_close(nt,h)==0);
    regular_call(&tmp,path,rw,0x6,3,XR_FILE_CREATE,0x60,XR_NT_NAME_COLLISION,0);
    h=regular_call(&tmp,path,rw,0x6,3,XR_FILE_OPEN,0x22,0,XR_FILE_OPENED);regular_read(&tmp,h,"fixture-A",9);CHECK(h&&xr_nt_close(nt,h)==0);
    regular_call(&tmp,path,ro,0x4,3,XR_FILE_OVERWRITE,0x22,XR_NT_ACCESS_DENIED,0);
    h=regular_call(&tmp,path,rw,0x2,3,XR_FILE_OVERWRITE,0x22,0,XR_FILE_OVERWRITTEN);
    regular_size(&tmp,h,0);regular_write(&tmp,h,"B",1);CHECK(h&&xr_nt_close(nt,h)==0);
    h=regular_call(&tmp,path,rw,0x4,3,XR_FILE_OVERWRITE_IF,0x22,0,XR_FILE_OVERWRITTEN);
    regular_size(&tmp,h,0);regular_write(&tmp,h,"C",1);CHECK(h&&xr_nt_close(nt,h)==0);
    h=regular_call(&tmp,path,rw,0x4,3,XR_FILE_SUPERSEDE,0x22,0,XR_FILE_SUPERSEDED);
    regular_size(&tmp,h,0);regular_write(&tmp,h,"D",1);CHECK(h&&xr_nt_close(nt,h)==0);
    CHECK(xr_nt_delete_file(nt,path)==0);
    h=regular_call(&tmp,path,rw,0x6,3,XR_FILE_SUPERSEDE,0x22,0,XR_FILE_SUPERSEDED);
    regular_size(&tmp,h,0);CHECK(h&&xr_nt_close(nt,h)==0&&xr_nt_delete_file(nt,path)==0);
    h=regular_call(&tmp,path,rw,0x80,3,XR_FILE_OVERWRITE_IF,0x22,0,XR_FILE_OVERWRITTEN);
    regular_size(&tmp,h,0);CHECK(h&&xr_nt_close(nt,h)==0&&xr_nt_delete_file(nt,path)==0);
    h=regular_call(&tmp,path,rw,0x6,3,XR_FILE_CREATE,0x60,0,XR_FILE_CREATED);
    regular_write(&tmp,h,"last",4);CHECK(h&&xr_nt_close(nt,h)==0);
    /* SaveGame uses a non-null allocation hint and a DELETE-only directory
     * handle; neither flag tuple should be mistaken for unsupported I/O. */
    const char *save_dir="U:\\xr-profile",*save_meta="U:\\xr-profile\\SaveMeta.xbx";
    XrMemory *m=tmp.memory;
    h=directory_call(&tmp,save_dir,0x10,XR_FILE_OPEN_IF,0x21,3,0,XR_FILE_CREATED);CHECK(h&&xr_nt_close(nt,h)==0);
    CHECK(xr_memory_write(m,0x6a00,save_meta,strlen(save_meta)));string_desc(m,0x6a40,0x6a00,strlen(save_meta),strlen(save_meta));
    CHECK(xr_guest_store(m,0x6aa0,8,4096));
    CHECK(call(&tmp,190,9,(uint32_t[]){0x6a60,rw,0x6a50,0x6a90,0x6aa0,4,0,3,0x22})==0&&load(m,0x6a94,4)==XR_FILE_CREATED);
    h=load(m,0x6a60,4);regular_size(&tmp,h,0);regular_write(&tmp,h,"meta",4);
    CHECK(xr_guest_store(m,0x5200,8,16384));CHECK(call(&tmp,226,5,(uint32_t[]){h,0x5000,0x5200,8,19})==0);regular_size(&tmp,h,4);
    CHECK(xr_guest_store(m,0x5200,8,2));CHECK(call(&tmp,226,5,(uint32_t[]){h,0x5000,0x5200,8,19})==0);regular_size(&tmp,h,2);
    CHECK(xr_guest_store(m,0x5200,8,0));CHECK(call(&tmp,226,5,(uint32_t[]){h,0x5000,0x5200,8,14})==0);regular_write(&tmp,h,"meta",4);CHECK(xr_nt_close(nt,h)==0);
    CHECK(call(&tmp,190,9,(uint32_t[]){0x6a60,rw,0x6a50,0x6a90,0x6aa0,4,0,3,0x22})==0&&load(m,0x6a94,4)==XR_FILE_OPENED);
    h=load(m,0x6a60,4);regular_read(&tmp,h,"meta",4);CHECK(xr_nt_close(nt,h)==0);
    CHECK(xr_guest_store(m,0x6aa0,8,UINT64_MAX));CHECK(call(&tmp,190,9,(uint32_t[]){0x6a60,rw,0x6a50,0x6a90,0x6aa0,4,0,3,0x22})==XR_NT_INVALID_PARAMETER);
    CHECK(xr_memory_write(m,0x6a00,save_dir,strlen(save_dir)));string_desc(m,0x6a40,0x6a00,strlen(save_dir),strlen(save_dir));
    CHECK(call(&tmp,202,6,(uint32_t[]){0x6a60,0x00110000,0x6a50,0x6a90,7,0x4021})==0&&load(m,0x6a94,4)==XR_FILE_OPENED);
    h=load(m,0x6a60,4);CHECK(h&&xr_nt_close(nt,h)==0);
    CHECK(xr_nt_open_directory_shared(nt,save_dir,XR_FILE_READ,3,&h)==0);
    CHECK(call(&tmp,202,6,(uint32_t[]){0x6a60,0x00110000,0x6a50,0x6a90,7,0x4021})==XR_NT_SHARING_VIOLATION);CHECK(xr_nt_close(nt,h)==0);
    CHECK(xr_nt_delete_file(nt,save_meta)==0);snprintf(host,sizeof host,"%s/xr-profile",dirs[2]);CHECK(rmdir(host)==0);
    if(report)fprintf(report,"save_meta_options=22 directory_options=4021 allocation_hint=validated delete_share=checked\n");
    /* Both other writeable mount roots are lazily provisioned. Read-only
     * creation never grants the resulting guest handle write permission. */
    h=regular_call(&tmp,"T:\\test.bin",ro,0x2,3,XR_FILE_CREATE,0x60,0,XR_FILE_CREATED);
    regular_size(&tmp,h,0);CHECK(call(&tmp,236,8,(uint32_t[]){h,0,0,0,0x5000,0x5800,1,0})==XR_NT_ACCESS_DENIED);
    CHECK(h&&xr_nt_close(nt,h)==0&&xr_nt_delete_file(nt,"T:\\test.bin")==0);
    h=regular_call(&tmp,"Z:\\test.bin",rw,0x4,3,XR_FILE_OPEN_IF,0x22,0,XR_FILE_CREATED);CHECK(h&&xr_nt_close(nt,h)==0&&xr_nt_delete_file(nt,"Z:\\test.bin")==0);
    regular_call(&tmp,"U:\\UDATA",rw,0x80,3,XR_FILE_OVERWRITE_IF,0x60,XR_NT_FILE_IS_A_DIRECTORY,0);
    regular_call(&tmp,"U:\\missing\\leaf.bin",rw,0x80,3,XR_FILE_OPEN_IF,0x22,XR_NT_PATH_NOT_FOUND,0);
    regular_call(&tmp,"U:\\..\\escape.bin",rw,0x80,3,XR_FILE_CREATE,0x60,XR_NT_ACCESS_DENIED,0);
    /* Seed our own read-only volume fixture using the host, then try all
     * mutating dispositions through the guest. Never touch a real disc. */
    snprintf(host,sizeof host,"%s/disc.bin",dirs[0]);FILE *f=fopen(host,"wb");CHECK(f);
    if(f){CHECK(fwrite("disc",1,4,f)==4);CHECK(fclose(f)==0);}
    for(unsigned i=0;i<=XR_FILE_OVERWRITE_IF;i++){
        regular_call(&tmp,"D:\\disc.bin",rw,0x80,3,i,0x60,XR_NT_ACCESS_DENIED,0);
        if(i!=XR_FILE_OPEN)regular_call(&tmp,"D:\\new.bin",ro,0x80,3,i,0x60,XR_NT_ACCESS_DENIED,0);
    }
    h=regular_call(&tmp,"D:\\disc.bin",ro,0x80,3,XR_FILE_OPEN,0x60,0,XR_FILE_OPENED);regular_read(&tmp,h,"disc",4);CHECK(h&&xr_nt_close(nt,h)==0);
    snprintf(host,sizeof host,"%s/new.bin",dirs[0]);CHECK(stat(host,&st)!=0);
    snprintf(host,sizeof host,"%s/disc.bin",dirs[0]);CHECK(remove(host)==0);
    /* A full handle table cannot cause destructive truncation. */
    uint32_t handles[128];unsigned count=0;
    while(count<128&&xr_nt_create_event(nt,false,false,&other)==0)handles[count++]=other;
    CHECK(count==128);
    regular_call(&tmp,path,rw,0x4,3,XR_FILE_OVERWRITE,0x22,XR_NT_NO_MEMORY,0);
    while(count)CHECK(xr_nt_close(nt,handles[--count])==0);
    h=regular_call(&tmp,path,ro,0x80,3,XR_FILE_OPEN,0x22,0,XR_FILE_OPENED);
    regular_read(&tmp,h,"last",4);CHECK(h&&xr_nt_close(nt,h)==0);
    snprintf(host,sizeof host,"%s/UDATA/xr-contract/TitleMeta.xbx",dirs[2]);CHECK(stat(host,&st)==0&&st.st_size==4);
    CHECK(xr_nt_delete_file(nt,path)==0);
    snprintf(host,sizeof host,"%s/UDATA/xr-contract",dirs[2]);CHECK(rmdir(host)==0);
    snprintf(host,sizeof host,"%s/UDATA",dirs[2]);CHECK(rmdir(host)==0);
    xr_nt_destroy(nt);for(unsigned i=0;i<4;i++)CHECK(rmdir(dirs[i])==0);CHECK(rmdir(base)==0);
    if(report)fprintf(report,"titlemeta_fixture_dispositions=0..5\n");
}
static uint32_t open_native(XrImports *r,const char *name,uint32_t desired,uint32_t options,uint32_t expected){
    XrMemory *m=r->memory;uint32_t attrs=0x6a50,desc=0x6a40,buf=0x6a00,out=0x6a60,io=0x6a90;
    CHECK(xr_memory_write(m,buf,name,strlen(name)));string_desc(m,desc,buf,strlen(name),strlen(name));
    CHECK(xr_guest_store(m,attrs,4,0)&&xr_guest_store(m,attrs+4,4,desc)&&xr_guest_store(m,attrs+8,4,0));
    CHECK(xr_guest_store(m,out,4,0xdeadbeef)&&xr_guest_store(m,io,8,UINT64_C(0xdeadbeefdeadbeef)));
    uint32_t st=call(r,202,6,(uint32_t[]){out,desired,attrs,io,3,options});
    if(st!=expected&&report)fprintf(report,"native=%s status=%08x expected=%08x\n",name,st,expected);
    CHECK(st==expected&&load(m,io,4)==expected&&load(m,io+4,4)==(expected?0:XR_FILE_OPENED));
    uint32_t h=load(m,out,4);if(st){CHECK(h==0xdeadbeef);return 0;}return h;
}
static void partition0_tests(XrImports *r,const char *root){
    char base[512],dirs[4][640],host[1024],alias[1024];struct stat st;
    snprintf(base,sizeof base,"%s/xr-partition0-contract-%llx",root,(unsigned long long)xr_monotonic_ns());
    CHECK(mkdir(base,0777)==0);
    for(unsigned i=0;i<4;i++)snprintf(dirs[i],sizeof dirs[i],"%s/%c",base,"DTUZ"[i]);
    XrMounts mounts={dirs[0],dirs[1],dirs[2],dirs[3]};XrNt *nt=xr_nt_create(&mounts);
    CHECK(nt);if(!nt)return;
    XrImports tmp={r->memory,nt,r->pages};XrMemory *m=r->memory;
    const char *raw="\\Device\\Harddisk0\\partition0",*upper="\\Device\\Harddisk0\\Partition0";
    CHECK(xr_nt_path(nt,raw,host,sizeof host,false)==0&&xr_nt_path(nt,"Z:\\partition0.bin",alias,sizeof alias,false)==0&&!strcmp(host,alias));
    CHECK(stat(host,&st)!=0);
    CHECK(xr_nt_path(nt,"\\Device\\Harddisk0\\partition0\\child",alias,sizeof alias,false)==XR_NT_INVALID_PARAMETER);
    open_native(&tmp,raw,0x80100000,0x21,XR_NT_NOT_A_DIRECTORY);
    CHECK(stat(host,&st)!=0);
    uint32_t h=open_native(&tmp,raw,0xc0100000,0x10,0);
    regular_size(&tmp,h,4096);regular_read(&tmp,h,"BRFR",4);
    /* Compatible opens share the host file, never the logical offset. */
    {
        uint32_t other=open_native(&tmp,upper,0xc0100000,0x10,0);
        XrFileInfo info;
        CHECK(other&&other!=h);
        CHECK(xr_nt_file_info(nt,other,&info)==0&&info.position==0);
        CHECK(xr_nt_file_set_position(nt,other,0x800)==0);
        char tag[16];size_t got=0;
        CHECK(xr_nt_read_file(nt,other,tag,sizeof tag,NULL,&got)==0&&got==sizeof tag&&!memcmp(tag,"****PARTINFO****",sizeof tag));
        CHECK(xr_nt_file_info(nt,h,&info)==0&&info.position==4);
        CHECK(xr_nt_close(nt,other)==0);
        CHECK(xr_nt_file_info(nt,h,&info)==0&&info.size==4096);
        XrHandle denied=0;
        CHECK(xr_nt_create_file_shared(nt,raw,XR_FILE_READ,XR_FILE_OPEN,0,&denied)==XR_NT_SHARING_VIOLATION);
    }
    /* A managed x86 stack has immutable guard pages, distinct from PCR and
     * native OSThread allocations. A file read that crosses either guard
     * must fail before modifying the valid part of the buffer or offset. */
    XrGuestThread guest={0};CHECK(xr_thread_guest_init(&guest,m,r->pages,32768,0,0,0));
    if(guest.stack){
        uint32_t base=guest.stack,top=base+guest.stack_size,lo=base-4096;
        CHECK(xr_pages_protection(r->pages,lo)==1&&xr_pages_protection(r->pages,top)==1);
        CHECK(xr_pages_protection(r->pages,base)==4&&xr_pages_protection(r->pages,top-1)==4);
        CHECK(!xr_pages_protect(r->pages,lo,4096,4)&&!xr_pages_protect(r->pages,top,4096,4));
        CHECK(!xr_pages_free(r->pages,lo,false)&&!xr_pages_free(r->pages,base,false));
        CHECK(!xr_pages_pin(r->pages,lo,1,false)&&!xr_pages_pin(r->pages,top,1,false));
        CHECK(!xr_ram_span(m,lo,1)&&!xr_ram_span(m,top,1)&&!xr_ram_span(m,top-4,8));
        CHECK(!xr_guest_store(m,lo|0x80000000u,4,1)&&!xr_guest_store(m,top,4,1));
        CHECK(xr_guest_store(m,top-4,4,0xfeedface)&&xr_guest_store(m,base,4,0xdeadbeef));
        CHECK(xr_guest_store(m,0x5200,8,0x800));
        CHECK(call(&tmp,219,8,(uint32_t[]){h,0,0,0,0x5000,top-4,512,0x5200})==XR_NT_INVALID_PARAMETER&&load(m,0x5004,4)==0&&load(m,top-4,4)==0xfeedface);
        CHECK(call(&tmp,219,8,(uint32_t[]){h,0,0,0,0x5000,base-4,512,0x5200})==XR_NT_INVALID_PARAMETER&&load(m,0x5004,4)==0&&load(m,base,4)==0xdeadbeef);
        CHECK(call(&tmp,236,8,(uint32_t[]){h,0,0,0,0x5000,top-4,512,0x5200})==XR_NT_INVALID_PARAMETER&&load(m,0x5004,4)==0);
        CHECK(call(&tmp,211,5,(uint32_t[]){h,0x5000,0x5100,8,14})==0&&load(m,0x5100,8)==4);
        /* Valid 512 byte buffer bounded by canaries within the stack. */
        uint32_t buf=top-516;
        CHECK(xr_guest_store(m,buf-4,4,0x55aaff00)&&xr_guest_store(m,buf+512,4,0xfeedface));
        CHECK(call(&tmp,219,8,(uint32_t[]){h,0,0,0,0x5000,buf,512,0x5200})==0&&load(m,0x5004,4)==512);
        CHECK(!memcmp(xr_ram_span(m,buf,16),"****PARTINFO****",16)&&load(m,buf-4,4)==0x55aaff00&&load(m,buf+512,4)==0xfeedface);
        xr_thread_guest_destroy(&guest);
        CHECK(xr_ram_span(m,lo,4096)!=NULL&&xr_ram_span(m,top,4096)!=NULL&&!xr_pages_allocation_info(r->pages,lo,&buf));
    }

    CHECK(h&&call(&tmp,211,5,(uint32_t[]){h,0x5000,0x5100,24,5})==0&&load(m,0x5108,8)==4096);
    CHECK(xr_guest_store(m,0x5200,8,0x800));
    CHECK(h&&call(&tmp,219,8,(uint32_t[]){h,0,0,0,0x5000,0x5900,512,0x5200})==0&&load(m,0x5004,4)==512);
    CHECK(!memcmp(xr_ram_span(m,0x5900,16),"****PARTINFO****",16));
    static const char *names[]={"XBOX_PART_X     ","XBOX_PART_Y     ","XBOX_PART_Z     ","XBOX_PART_C     ","XBOX_PART_E     "};
    static const uint32_t starts[]={0x400,0x177400,0x2ee400,0x465400,0x55f400};
    static const uint32_t sizes[]={0x177000,0x177000,0x177000,0xfa000,0x465400};
    for(unsigned i=0;i<5;i++){uint32_t e=0x5900+48+i*32;
        CHECK(!memcmp(xr_ram_span(m,e,16),names[i],16));CHECK(load(m,e+16,4)==0x80000000u);
        CHECK(load(m,e+20,4)==starts[i]);CHECK(load(m,e+24,4)==sizes[i]);CHECK(load(m,e+28,4)==0);}
    for(unsigned i=16;i<48;i++)CHECK(load(m,0x5900+i,1)==0);
    for(unsigned i=48+5*32;i<512;i++)CHECK(load(m,0x5900+i,1)==0);
    /* FilePositionInformation follows the actual descriptor offset. */
    CHECK(call(&tmp,211,5,(uint32_t[]){h,0x5000,0x5100,8,14})==0&&load(m,0x5100,8)==0xa00);
    CHECK(xr_guest_store(m,0x5900,8,UINT64_C(0xaaaaaaaaaaaaaaaa)));
    CHECK(call(&tmp,219,8,(uint32_t[]){h,0,0,0,0x5000,0x5900,4,0})==0&&load(m,0x5000,4)==0&&load(m,0x5004,4)==4);
    CHECK(load(m,0x5900,4)==0&&load(m,0x5904,4)==0xaaaaaaaa);
    CHECK(call(&tmp,211,5,(uint32_t[]){h,0x5000,0x5100,8,14})==0&&load(m,0x5100,8)==0xa04);
    /* Restore the table buffer for the entry checks below. */
    CHECK(call(&tmp,219,8,(uint32_t[]){h,0,0,0,0x5000,0x5900,512,0x5200})==0&&load(m,0x5000,4)==0&&load(m,0x5004,4)==512);
    const uint8_t *ios=xr_ram_span(m,0x5000,8);
    CHECK(ios&&ios[0]==0&&ios[1]==0&&ios[2]==0&&ios[3]==0&&ios[4]==0&&ios[5]==2&&ios[6]==0&&ios[7]==0);



    for(unsigned i=0;i<5;i++){
        CHECK(load(m,0x5900+48+32*i+16,4)==0x80000000u);
        CHECK(load(m,0x5900+48+32*i+20,4)==starts[i]&&load(m,0x5900+48+32*i+24,4)==sizes[i]);
    }
    CHECK(xr_guest_store(m,0x5200,8,0xf00)&&xr_memory_write(m,0x5800,"saved",5));
    CHECK(h&&call(&tmp,236,8,(uint32_t[]){h,0,0,0,0x5000,0x5800,5,0x5200})==0&&load(m,0x5004,4)==5);
    CHECK(call(&tmp,211,5,(uint32_t[]){h,0x5000,0x5100,8,14})==0&&load(m,0x5100,8)==0xf05);
    XrHandle completed=0;int64_t immediate=0;CHECK(xr_nt_create_event(nt,false,false,&completed)==0);
    CHECK(call(&tmp,236,8,(uint32_t[]){h,completed,0,0x5000,0x5000,0x5800,5,0x5200})==0&&load(m,0x5004,4)==5);
    CHECK(xr_nt_wait_many(nt,&completed,1,false,false,&immediate)==0);
    CHECK(xr_nt_wait_many(nt,&completed,1,false,false,&immediate)==XR_NT_TIMEOUT);
    CHECK(call(&tmp,236,8,(uint32_t[]){h,0xffffffff,0,0,0x5000,0x5800,5,0x5200})==XR_NT_INVALID_HANDLE&&load(m,0x5004,4)==0);
    CHECK(call(&tmp,236,8,(uint32_t[]){h,completed,0x1234,0,0x5000,0x5800,5,0x5200})==XR_NT_NOT_SUPPORTED);
    CHECK(xr_nt_close(nt,completed)==0);
    CHECK(xr_memory_write(m,0x5800,"!",1));
    CHECK(call(&tmp,236,8,(uint32_t[]){h,0,0,0,0x5000,0x5800,1,0})==0&&load(m,0x5000,4)==0&&load(m,0x5004,4)==1);
    CHECK(call(&tmp,211,5,(uint32_t[]){h,0x5000,0x5100,8,14})==0&&load(m,0x5100,8)==0xf06);

    CHECK(h&&xr_nt_flush_file(nt,h)==0&&xr_nt_close(nt,h)==0);
    /* Repeat the synchronous read/write open after an actual write. It
     * must start at offset zero and preserve guest metadata and sharing. */
    h=open_native(&tmp,upper,0xc0100000,0x10,0);
    CHECK(h&&call(&tmp,211,5,(uint32_t[]){h,0x5000,0x5100,8,14})==0&&load(m,0x5100,8)==0);
    regular_read(&tmp,h,"BRFR",4);
    XrHandle denied=0;
    CHECK(xr_nt_create_file_shared(nt,raw,XR_FILE_READ,XR_FILE_OPEN,0,&denied)==XR_NT_SHARING_VIOLATION);
    CHECK(!denied&&h&&xr_nt_close(nt,h)==0);
    h=open_native(&tmp,upper,0x80100000,0x60,0);
    CHECK(xr_guest_store(m,0x5200,8,0xf00));
    CHECK(h&&call(&tmp,219,8,(uint32_t[]){h,0,0,0,0x5000,0x5900,5,0x5200})==0&&load(m,0x5004,4)==5&&!memcmp(xr_ram_span(m,0x5900,5),"saved",5));
    CHECK(call(&tmp,219,8,(uint32_t[]){h,0,0,0,0x5000,0x5900,1,0})==0&&load(m,0x5004,4)==1&&load(m,0x5900,1)=='!');
    CHECK(call(&tmp,211,5,(uint32_t[]){h,0x5000,0x5100,8,14})==0&&load(m,0x5100,8)==0xf06);
    /* Short reads succeed with the actual byte count, not requested size. */
    CHECK(xr_guest_store(m,0x5200,8,4094)&&xr_guest_store(m,0x5900,4,0xaaaaaaaa));
    CHECK(call(&tmp,219,8,(uint32_t[]){h,0,0,0,0x5000,0x5900,4,0x5200})==0&&load(m,0x5000,4)==0&&load(m,0x5004,4)==2&&load(m,0x5900,4)==0xaaaa0000);
    CHECK(call(&tmp,211,5,(uint32_t[]){h,0x5000,0x5100,8,14})==0&&load(m,0x5100,8)==4096);
    CHECK(call(&tmp,219,8,(uint32_t[]){h,0,0,0,0x5000,0x5900,4,0})==XR_NT_EOF&&load(m,0x5000,4)==XR_NT_EOF&&load(m,0x5004,4)==0);
    CHECK(h&&call(&tmp,236,8,(uint32_t[]){h,0,0,0,0x5000,0x5800,5,0x5200})==XR_NT_ACCESS_DENIED);
    CHECK(h&&xr_nt_close(nt,h)==0&&stat(host,&st)==0&&st.st_size==4096);
    /* Dollar is legal, but OPEN on missing leaves must not try mkdir/opendir. */
    const char *missing="t:\\$u\\contentmeta.xbx";
    regular_call(&tmp,missing,0x80100080,0,1,XR_FILE_OPEN,0x60,XR_NT_NAME_NOT_FOUND,0);
    /* Also verify counted C-string paths and the pseudo DOS root. An
     * embedded NUL cannot hide a suffix or bypass traversal checks. */
    CHECK(xr_guest_store(m,0x6a50,4,0xfffffffd));
    CHECK(xr_memory_write(m,0x6a00,missing,strlen(missing)+1));
    string_desc(m,0x6a40,0x6a00,strlen(missing)+1,strlen(missing)+1);
    uint32_t a[]={0x6a60,0x80100080,0x6a50,0x6a90,0,0,1,XR_FILE_OPEN,0x60};
    CHECK(call(&tmp,190,9,a)==XR_NT_NAME_NOT_FOUND&&load(m,0x6a90,4)==XR_NT_NAME_NOT_FOUND);
    CHECK(xr_guest_store(m,0x6a00+strlen(missing)+1,1,'x'));
    string_desc(m,0x6a40,0x6a00,strlen(missing)+2,strlen(missing)+2);
    CHECK(call(&tmp,190,9,a)==XR_NT_INVALID_PARAMETER);
    CHECK(stat(dirs[1],&st)!=0);
    h=directory_call(&tmp,"T:\\$u",0x10,XR_FILE_OPEN_IF,0x21,3,0,XR_FILE_CREATED);CHECK(h&&xr_nt_close(nt,h)==0);
    regular_call(&tmp,missing,0x80100000,0x80,3,XR_FILE_OPEN,0x20,XR_NT_NAME_NOT_FOUND,0);
    h=regular_call(&tmp,missing,0xc0100000,0x80,3,XR_FILE_OPEN_IF,0x22,0,XR_FILE_CREATED);
    regular_write(&tmp,h,"fixture",7);CHECK(h&&xr_nt_close(nt,h)==0);
    h=open_native(&tmp,missing,0x80100000,0x20,0);regular_read(&tmp,h,"fixture",7);CHECK(h&&xr_nt_close(nt,h)==0);
    CHECK(xr_nt_delete_file(nt,missing)==0);
    snprintf(alias,sizeof alias,"%s/$u",dirs[1]);CHECK(rmdir(alias)==0);
    CHECK(xr_nt_link_create(nt,"T:","\\Device\\Harddisk0\\partition1\\TDATA")==0);
    regular_call(&tmp,missing,0x80100080,0,1,XR_FILE_OPEN,0x60,XR_NT_NAME_NOT_FOUND,0);
    CHECK(xr_nt_link_delete(nt,"T:")==0);
    CHECK(xr_nt_path(nt,"T:\\$c\\file",alias,sizeof alias,false)==0);
    CHECK(xr_nt_path(nt,"T:\\$s\\file",alias,sizeof alias,false)==0);
    CHECK(xr_nt_path(nt,"T:\\$u\\..\\file",alias,sizeof alias,false)==XR_NT_ACCESS_DENIED);
    const char *bad[]={"T:\\$u\\a:b","T:\\$u\\a*b","T:\\$u\\a?b","T:\\$u\\a<b","T:\\$u\\a>b","T:\\$u\\a|b"};
    for(unsigned i=0;i<sizeof bad/sizeof bad[0];i++)CHECK(xr_nt_path(nt,bad[i],alias,sizeof alias,false)==XR_NT_INVALID_PARAMETER);
    xr_nt_destroy(nt);CHECK(remove(host)==0&&rmdir(dirs[3])==0&&rmdir(dirs[1])==0&&rmdir(base)==0);
    if(report)fprintf(report,"partition0_fixture=4096 bytes; LBA4 table; dollar_names; eeprom_0a; sequential_io; short_read; eof\n");
}
static void page_tests(XrImports *r){
    XrMemory *m=r->memory;
    uint32_t pool=call(r,15,2,(uint32_t[]){123,0x41414141});CHECK(pool!=0);
    CHECK(call(r,23,1,(uint32_t[]){pool})==123);
    CHECK(!xr_pages_free(r->pages,pool,false));
    CHECK(call(r,17,1,(uint32_t[]){pool})==0&&call(r,23,1,(uint32_t[]){pool})==0);
    uint32_t a=call(r,166,5,(uint32_t[]){8192,0x220000,0x22ffff,16384,4});
    CHECK(a>=0x80220000&&a<=0x8022e000&&!(a&16383));
    CHECK(call(r,173,1,(uint32_t[]){a+123})==(a&0x3ffffff)+123);
    CHECK(call(r,180,1,(uint32_t[]){a+4096})==8192&&call(r,179,1,(uint32_t[]){a})==4);
    CHECK(!call(r,166,5,(uint32_t[]){8192,0x220000,0x220fff,4096,4}));
    CHECK(!call(r,166,5,(uint32_t[]){8192,0,0xffffffff,4096,2}));
    uint32_t cached=call(r,166,5,(uint32_t[]){4096,0,0xffffffff,4096,0x404});
    CHECK(cached&&xr_guest_store(m,cached,4,0x1234)&&load(m,cached,4)==0x1234&&call(r,171,1,(uint32_t[]){cached})==0);
    cached=call(r,166,5,(uint32_t[]){4096,0,0xffffffff,4096,0x204});
    CHECK(cached&&call(r,171,1,(uint32_t[]){cached})==0);
    CHECK(!call(r,166,5,(uint32_t[]){4096,0,0xffffffff,4096,0x604}));
    CHECK(call(r,175,3,(uint32_t[]){a+4095,2,0})==0);
    CHECK(call(r,176,2,(uint32_t[]){a&0x3ffffff,0})==0);
    CHECK(call(r,171,1,(uint32_t[]){a})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,175,3,(uint32_t[]){a+4095,2,1})==0);
    CHECK(call(r,175,3,(uint32_t[]){a,8192,1})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,171,1,(uint32_t[]){a})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,176,2,(uint32_t[]){a&0x3ffffff,1})==0);
    CHECK(call(r,176,2,(uint32_t[]){a&0x3ffffff,1})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,171,1,(uint32_t[]){a})==0&&call(r,179,1,(uint32_t[]){a})==1);
    CHECK(call(r,175,3,(uint32_t[]){a,1,0})==XR_NT_INVALID_PARAMETER);
    CHECK(xr_guest_store(m,0x4010,4,36));
    CHECK(call(r,181,1,(uint32_t[]){0x4010})==0&&load(m,0x4014,4)==16384&&load(m,0x4018,4)==512);
    uint32_t stat_pool=call(r,15,2,(uint32_t[]){4097,0});CHECK(stat_pool!=0);
    CHECK(call(r,181,1,(uint32_t[]){0x4010})==0&&load(m,0x4018,4)==510&&load(m,0x4028,4)==2);
    CHECK(call(r,17,1,(uint32_t[]){stat_pool})==0);
    /* The caller supplies a full fixed-size output, even if not initialized. */
    CHECK(xr_guest_store(m,0x4010,4,0));CHECK(call(r,181,1,(uint32_t[]){0x4010})==0&&load(m,0x4010,4)==36);
    CHECK(call(r,181,1,(uint32_t[]){0xffffffff})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,1,0,NULL)==0);CHECK(call(r,4,1,(uint32_t[]){0x4800})==0&&call(r,1,0,NULL)==0x4800);
    CHECK(call(r,4,1,(uint32_t[]){0xffffffff})==XR_NT_INVALID_PARAMETER&&call(r,1,0,NULL)==0x4800);
    CHECK(call(r,4,1,(uint32_t[]){0})==0&&call(r,1,0,NULL)==0);
    const uint8_t key[]={0x00,0xff,0x02,0x03,0xaa,0x55,0x7e,0x80};const uint8_t parity[]={0x01,0xfe,0x02,0x02,0xab,0x54,0x7f,0x80};
    CHECK(xr_memory_write(m,0x4800,key,8));CHECK(call(r,346,2,(uint32_t[]){0x4800,8})==0);
    CHECK(!memcmp(xr_ram_span(m,0x4800,8),parity,8));CHECK(call(r,346,2,(uint32_t[]){0xffffffff,1})==XR_NT_INVALID_PARAMETER);
    uint32_t top=call(r,169,2,(uint32_t[]){7000,0});CHECK(top!=0);
    CHECK(call(r,170,2,(uint32_t[]){top-4,top-8192})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,170,2,(uint32_t[]){top,top-8192})==0);
    CHECK(call(r,320,2,(uint32_t[]){0x4000,16})==0&&load(m,0x4000,8)==0);
}
static void gpu_tests(XrImports *r){
    uint32_t address=call(r,168,2,(uint32_t[]){UINT32_MAX,0x7800});
    CHECK(address!=0&&load(r->memory,0x7800,4)==0);
    CHECK(call(r,168,2,(uint32_t[]){65536,0x7800})==address+65536);
    CHECK(call(r,168,2,(uint32_t[]){256*1024,0x7800})==0);
    CHECK(!xr_pages_free(r->pages,address,true));
    CHECK(call(r,168,2,(uint32_t[]){128*1024,0})==address);
}
static void rtl_tests(XrImports *r){
    XrMemory *m=r->memory;uint8_t cp[]={0x41,0x80,0xc9};
    CHECK(xr_memory_write(m,0x4100,cp,3));string_desc(m,0x4200,0x4100,3,3);
    CHECK(call(r,260,3,(uint32_t[]){0x4210,0x4200,1})==0&&load(m,0x4210,2)==6);
    uint32_t wide=(uint32_t)load(m,0x4214,4);
    CHECK(load(m,wide,2)==0x41&&load(m,wide+2,2)==0x20ac&&load(m,wide+4,2)==0xc9&&load(m,wide+6,2)==0);
    CHECK(call(r,290,2,(uint32_t[]){0x4220,wide})==0&&load(m,0x4220,2)==6);
    CHECK(call(r,308,3,(uint32_t[]){0x4230,0x4220,1})==0&&load(m,0x4230,2)==3);
    CHECK(!memcmp(xr_ram_span(m,(uint32_t)load(m,0x4234,4),3),cp,3));
    CHECK(call(r,286,1,(uint32_t[]){0x4230})==0&&call(r,287,1,(uint32_t[]){0x4210})==0);
    uint8_t lower[]={0x61,0x80,0xe9};CHECK(xr_memory_write(m,0x4300,lower,3));string_desc(m,0x4310,0x4300,3,3);
    CHECK(call(r,279,3,(uint32_t[]){0x4200,0x4310,0})==0&&call(r,279,3,(uint32_t[]){0x4200,0x4310,1})==1);
    CHECK(call(r,301,1,(uint32_t[]){XR_NT_ACCESS_DENIED})==5&&call(r,301,1,(uint32_t[]){XR_NT_NAME_NOT_FOUND})==2);
    uint16_t time[]={2000,2,29,23,59,58,123,0};for(unsigned i=0;i<8;i++)CHECK(xr_guest_store(m,0x4400+i*2,2,time[i]));
    CHECK(call(r,304,2,(uint32_t[]){0x4400,0x4500})==1);
    CHECK(call(r,305,2,(uint32_t[]){0x4500,0x4600})==0);
    for(unsigned i=0;i<7;i++)CHECK(load(m,0x4600+i*2,2)==time[i]);
    CHECK(load(m,0x460e,2)==2);CHECK(xr_guest_store(m,0x4400,2,1900));CHECK(call(r,304,2,(uint32_t[]){0x4400,0x4500})==0);
}
typedef struct {XrNt *nt;atomic_uint stage;} LockJob;
static int lock_worker(void *arg){
    LockJob *job=arg;atomic_store(&job->stage,1);
    if(xr_nt_critical_enter(job->nt,0x6000)!=0)return 1;
    atomic_store(&job->stage,2);
    return xr_nt_critical_leave(job->nt,0x6000)!=0;
}
static void vm_tests(XrImports *r){
    XrMemory *m=r->memory;uint64_t value=0;
    uint32_t a[]={0x6800,0,0x6804,0x102000,4};
    CHECK(xr_guest_store(m,0x6800,4,0)&&xr_guest_store(m,0x6804,4,12288));
    CHECK(call(r,184,5,a)==0);
    uint32_t base=load(m,0x6800,4);if(!base)return;
    CHECK(base==0x3fd000&&load(m,0x6804,4)==12288);
    CHECK(!xr_guest_load(m,base,4,&value)&&!xr_guest_store(m,base,4,1));
    CHECK(call(r,217,2,(uint32_t[]){base,0x6900})==0&&load(m,0x6910,4)==0x2000&&load(m,0x690c,4)==12288);
    CHECK(xr_guest_store(m,0x6800,4,base+4096)&&xr_guest_store(m,0x6804,4,128));a[3]=0x1000;
    CHECK(call(r,184,5,a)==0&&load(m,0x6804,4)==4096);
    CHECK(xr_guest_store(m,base+4096,4,0x12345678));
    CHECK(call(r,217,2,(uint32_t[]){base+4096,0x6900})==0&&load(m,0x6910,4)==0x1000&&load(m,0x690c,4)==4096);
    CHECK(call(r,184,5,a)==0&&load(m,base+4096,4)==0x12345678);
    CHECK(call(r,182,3,(uint32_t[]){base+4096,4096,2})==0);
    CHECK(call(r,184,5,a)==0&&!xr_guest_store(m,base+4096,4,0));
    CHECK(call(r,199,3,(uint32_t[]){0x6800,0x6804,0x4000})==0&&!xr_guest_load(m,base+4096,4,&value));
    CHECK(call(r,184,5,a)==0&&load(m,base+4096,4)==0);
    CHECK(xr_guest_store(m,0x6800,4,base)&&xr_guest_store(m,0x6804,4,0));
    CHECK(call(r,199,3,(uint32_t[]){0x6800,0x6804,0x8000})==0);
    CHECK(call(r,217,2,(uint32_t[]){base,0x6900})==0&&load(m,0x6910,4)==0x10000);
    CHECK(xr_guest_store(m,0x6804,4,4096));a[3]=0x3000;
    CHECK(call(r,184,5,a)==0);base=load(m,0x6800,4);CHECK(base!=0&&xr_guest_store(m,base,4,1));
    CHECK(xr_guest_store(m,0x6804,4,0)&&call(r,199,3,(uint32_t[]){0x6800,0x6804,0x8000})==0);
    CHECK(xr_guest_store(m,0x6804,4,4096));a[3]=0x800000;
    CHECK(call(r,184,5,a)==XR_NT_NOT_SUPPORTED);
    a[3]=0x801000;
    CHECK(call(r,184,5,a)==0);base=load(m,0x6800,4);
    CHECK(base!=0&&load(m,base,4)==0&&xr_guest_store(m,base,4,0xffffffff));
    CHECK(xr_guest_store(m,0x6804,4,0)&&call(r,199,3,(uint32_t[]){0x6800,0x6804,0x8000})==0);
}
static void critical_tests(XrImports *r){
    CHECK(call(r,291,1,(uint32_t[]){0x6021})==0);
    CHECK(call(r,277,1,(uint32_t[]){0x80006021})==0);
    CHECK(call(r,294,1,(uint32_t[]){0x6021})==0);
    CHECK(call(r,277,1,(uint32_t[]){0})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,291,1,(uint32_t[]){0x6000})==0);
    CHECK(call(r,277,1,(uint32_t[]){0x6000})==0&&call(r,277,1,(uint32_t[]){0x6000})==0);
    LockJob job={.nt=r->nt,.stage=ATOMIC_VAR_INIT(0)};
    XrThread *t=xr_thread_start(lock_worker,&job,65536,16);CHECK(t!=NULL);
    if(t){
        for(unsigned i=0;i<100&&!atomic_load(&job.stage);i++)xr_sleep_ns(1000000);
        CHECK(atomic_load(&job.stage)==1);
        CHECK(call(r,294,1,(uint32_t[]){0x6000})==0);xr_sleep_ns(3000000);
        CHECK(atomic_load(&job.stage)==1);
        CHECK(call(r,294,1,(uint32_t[]){0x6000})==0);
        int rc=-1;CHECK(xr_thread_join(&t,&rc)&&rc==0&&atomic_load(&job.stage)==2);
    }else{call(r,294,1,(uint32_t[]){0x6000});call(r,294,1,(uint32_t[]){0x6000});}
    extern uint32_t xr_nt_cs_yields(XrNt *);
    extern void xr_nt_cs_progress(void);
    /* These two addresses collide in the critical-section index.
     * They must retain separate owners and recursion depths. */
    CHECK(xr_nt_critical_enter(r->nt,0x6000)==0);
    CHECK(xr_nt_critical_enter(r->nt,0x6200)==0);
    CHECK(xr_nt_critical_leave(r->nt,0x6000)==0);
    CHECK(xr_nt_critical_leave(r->nt,0x6000)==XR_NT_INVALID_PARAMETER);
    CHECK(xr_nt_critical_leave(r->nt,0x6200)==0);
    uint32_t yields=xr_nt_cs_yields(r->nt);bool ok=true;xr_nt_cs_progress();
    for(unsigned i=0;i<999;i++)ok&=xr_nt_critical_enter(r->nt,0x6000)==0&&xr_nt_critical_leave(r->nt,0x6000)==0;
    CHECK(ok&&xr_nt_cs_yields(r->nt)==yields);
    CHECK(xr_nt_critical_enter(r->nt,0x6000)==0&&xr_nt_critical_leave(r->nt,0x6000)==0&&xr_nt_cs_yields(r->nt)==yields+1);
    /* A Present epoch and a genuinely blocking delay reset the streak. */
    for(unsigned i=0;i<999;i++)ok&=xr_nt_critical_enter(r->nt,0x6000)==0&&xr_nt_critical_leave(r->nt,0x6000)==0;
    xr_nt_cs_progress();CHECK(xr_nt_critical_enter(r->nt,0x6000)==0&&xr_nt_critical_leave(r->nt,0x6000)==0&&xr_nt_cs_yields(r->nt)==yields+1);
    for(unsigned i=0;i<998;i++)ok&=xr_nt_critical_enter(r->nt,0x6000)==0&&xr_nt_critical_leave(r->nt,0x6000)==0;
    CHECK(xr_nt_delay(r->nt,-10000,0,false)==0);
    CHECK(xr_nt_critical_enter(r->nt,0x6000)==0&&xr_nt_critical_leave(r->nt,0x6000)==0&&xr_nt_cs_yields(r->nt)==yields+1);
    CHECK(xr_nt_critical_enter(r->nt,0x6100)==0);xr_nt_cs_progress();
    for(unsigned i=0;i<1000;i++)ok&=xr_nt_critical_enter(r->nt,0x6000)==0&&xr_nt_critical_leave(r->nt,0x6000)==0;
    CHECK(ok&&xr_nt_cs_yields(r->nt)==yields+1&&xr_nt_critical_leave(r->nt,0x6100)==0);
    if(report)fprintf(report,"cs_poll_yield_contract=1 threshold=1000 reset_present_wait=1 nested_safe=1\n");
    CHECK(xr_nt_critical_leave(r->nt,0x6000)==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,294,1,(uint32_t[]){0x6000})==0); /* VOID ABI, redundant leave guarded */
}
static void timer_tests(XrImports *r){
    uint64_t due=(uint64_t)(int64_t)-30000;int64_t timeout=-1000000,zero=0;
    CHECK(call(r,113,2,(uint32_t[]){0x6100,1})==0);
    CHECK(call(r,149,4,(uint32_t[]){0x6100,(uint32_t)due,(uint32_t)(due>>32),0})==0);
    CHECK(xr_ke_wait_for_single_object(r->nt,0x6100,&timeout)==0);
    CHECK(xr_ke_wait_for_single_object(r->nt,0x6100,&zero)==XR_NT_TIMEOUT);
    CHECK(call(r,97,1,(uint32_t[]){0x6100})==0);
    due=(uint64_t)(int64_t)-1000000;
    CHECK(call(r,149,4,(uint32_t[]){0x6100,(uint32_t)due,(uint32_t)(due>>32),0})==0);
    CHECK(call(r,97,1,(uint32_t[]){0x6100})==1);
    CHECK(call(r,149,4,(uint32_t[]){0x6100,0,0,0x1234})==XR_NT_NOT_SUPPORTED);
    CHECK(call(r,113,2,(uint32_t[]){0x6200,0})==0);
    due=(uint64_t)(int64_t)-10000;
    CHECK(call(r,150,5,(uint32_t[]){0x6200,(uint32_t)due,(uint32_t)(due>>32),2,0})==0);
    CHECK(xr_ke_wait_for_single_object(r->nt,0x6200,&timeout)==0);
    CHECK(xr_ke_wait_for_single_object(r->nt,0x6200,&zero)==0);
    CHECK(call(r,97,1,(uint32_t[]){0x6200})==1);
}
static void device_tests(XrImports *r){
    XrMemory *m=r->memory;
    const char *name="\\Device\\XRContract";CHECK(xr_memory_write(m,0x7800,name,strlen(name)));string_desc(m,0x7840,0x7800,strlen(name),strlen(name));
    CHECK(call(r,65,6,(uint32_t[]){0x7900,128,0x7840,7,1,0x7850})==0);
    uint32_t dev=(uint32_t)load(m,0x7850,4);CHECK(dev&&load(m,dev,2)==3&&load(m,dev+2,2)==0x48&&load(m,dev+8,4)==0x7900);
    CHECK(load(m,dev+0x18,4)==dev+0x48&&load(m,dev+0x1c,1)==7&&load(m,dev+0x2c,4)==dev+0x2c);
    CHECK(load(m,dev+0x48,4)==0&&load(m,dev+0x48+124,4)==0);
    CHECK(call(r,65,6,(uint32_t[]){0x7900,128,0x7840,7,0,0x7854})==XR_NT_NAME_COLLISION);
    CHECK(call(r,17,1,(uint32_t[]){dev})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,247,5,(uint32_t[]){0x7840,0x40,0,0,0x7854})==0&&load(m,0x7854,4)==dev&&load(m,dev+4,4)==2);
    CHECK(call(r,68,1,(uint32_t[]){dev})==XR_NT_ACCESS_DENIED);
    CHECK(xr_nt_reference_pointer(r->nt,m,dev)==0&&load(m,dev+4,4)==3);
    CHECK(xr_nt_dereference_object(r->nt,m,dev)==0&&xr_nt_dereference_object(r->nt,m,dev)==0&&load(m,dev+4,4)==1);
    CHECK(xr_nt_dereference_object(r->nt,m,dev)==XR_NT_INVALID_HANDLE);
    CHECK(call(r,68,1,(uint32_t[]){dev})==0&&call(r,68,1,(uint32_t[]){dev})==XR_NT_INVALID_HANDLE);
    CHECK(call(r,247,5,(uint32_t[]){0x7840,0x40,0,0,0x7854})==XR_NT_NAME_NOT_FOUND&&load(m,0x7854,4)==0);
    CHECK(call(r,65,6,(uint32_t[]){0,70000,0,7,0,0x7850})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,3,6,(uint32_t[]){0,0,0x1234,0,0,0})==0);
    CHECK(call(r,2,4,(uint32_t[]){0,1,0,0x7850})==0&&load(m,0x7850,4)==0x1234);
    CHECK(call(r,2,4,(uint32_t[]){0,6,0,0x7850})==0&&load(m,0x7850,4)==0x00400104);
    CHECK(call(r,2,4,(uint32_t[]){0,9,1,0})==0);
    CHECK(call(r,2,4,(uint32_t[]){0,9,0,0x7850})==0&&load(m,0x7850,4)==0x57);
    CHECK(call(r,2,4,(uint32_t[]){0,9,1,0xffffffff})==XR_NT_INVALID_PARAMETER);
    /* A previous query left an odd result. The progressive field query
     * must overwrite it without changing the programmed display mode. */
    CHECK(call(r,2,4,(uint32_t[]){0xfd000000,0x0f,0,0x7850})==0&&load(m,0x7850,4)==0);
    CHECK(call(r,2,4,(uint32_t[]){0xfd000000,0x0f,0,0})==0);
    CHECK(call(r,2,4,(uint32_t[]){0xfd000000,0x0f,0,0xffffffff})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,2,4,(uint32_t[]){0,1,0,0x7850})==0&&load(m,0x7850,4)==0x1234);
    CHECK(call(r,2,4,(uint32_t[]){0,0xff,0,0x7850})==XR_NT_NOT_SUPPORTED);
    CHECK(call(r,50,4,(uint32_t[]){0x20,0x1b,0,0x45})==0);
    CHECK(call(r,45,4,(uint32_t[]){0x20,0x1b,0,0x7850})==0&&load(m,0x7850,4)==0x45);
    CHECK(call(r,45,4,(uint32_t[]){0x20,4,0,0x7850})==0&&load(m,0x7850,4)==4);
    CHECK(call(r,50,4,(uint32_t[]){0x20,0xff,0,0})==XR_NT_NOT_SUPPORTED);
    CHECK(xr_guest_store(m,0x7860,8,UINT64_C(132000000000000000)));
    uint64_t before=xr_nt_system_time(r->nt);CHECK(call(r,228,2,(uint32_t[]){0x7860,0x7868})==0&&load(m,0x7868,8)>=before);
    CHECK(call(r,128,1,(uint32_t[]){0x7870})==0&&load(m,0x7870,8)>=UINT64_C(132000000000000000)&&load(m,0x7870,8)<UINT64_C(132000000010000000));
    CHECK(xr_guest_store(m,0x7860,8,UINT64_MAX)&&call(r,228,2,(uint32_t[]){0x7860,0})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,358,0,NULL)==0&&call(r,49,1,(uint32_t[]){0})==XR_NT_NOT_SUPPORTED&&call(r,358,0,NULL)==0);
}
static void protection_tests(XrImports *r){
    XrMemory *m=r->memory;uint32_t a=0;
    CHECK(xr_pages_alloc(r->pages,0,8192,4096,false,&a,NULL));
    if(!a)return;
    CHECK(xr_guest_store(m,a,4,0x12345678));
    CHECK(xr_guest_store(m,a|0xf0000000u,4,0x89abcdef)&&load(m,a|0x80000000u,4)==0x89abcdef);
    CHECK(xr_ram_span(m,a|0xf0000000u,4)==xr_ram_span(m,a,4));
    CHECK(xr_pages_pin(r->pages,a|0xf0000000u,4096,false)&&xr_pages_pin(r->pages,a,4096,true));
    CHECK(xr_guest_store(m,a,4,0x12345678)&&load(m,a|0xf0000000u,4)==0x12345678);
    CHECK(call(r,182,3,(uint32_t[]){a,4096,2})==0);
    CHECK(load(m,a,4)==0x12345678&&call(r,179,1,(uint32_t[]){a})==2);
    CHECK(!xr_guest_store(m,a,4,0)&&!xr_guest_store(m,a|0x80000000,1,0)&&!xr_ram_span(m,a,4));
    CHECK(!xr_memory_access(m,a,1,XR_ACCESS_EXECUTE));
    CHECK(!xr_guest_store(m,a|0xf0000000u,4,0)&&load(m,a|0xf0000000u,4)==0x12345678);
    CHECK(xr_pages_protection(r->pages,a|0xf0000000u)==2&&!xr_ram_span(m,a|0xf0000000u,4));
    CHECK(xr_pages_protect(r->pages,a|0xf0000000u,4096,1)&&!xr_memory_access(m,a|0x80000000u,4,XR_ACCESS_READ));
    CHECK(call(r,182,3,(uint32_t[]){a,4096,1})==0);
    uint64_t v;CHECK(!xr_guest_load(m,a,4,&v)&&!xr_guest_load(m,a|0xf0000000u,4,&v));
    CHECK(call(r,182,3,(uint32_t[]){a,4096,0x40})==0&&xr_memory_access(m,a,1,XR_ACCESS_EXECUTE));
    CHECK(call(r,182,3,(uint32_t[]){a+4096,4096,2})==0);
    CHECK(xr_guest_store(m,a+4095,1,0x5a));
    CHECK(!xr_guest_store(m,a+4095,2,0xaaee)&&load(m,a+4095,1)==0x5a);
    CHECK(call(r,182,3,(uint32_t[]){a,12288,4})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,182,3,(uint32_t[]){a,4096,0xff})==XR_NT_INVALID_PARAMETER);
    CHECK(xr_pages_free(r->pages,a,false));
    uint32_t c=call(r,165,1,(uint32_t[]){5000});CHECK(c!=0);
    CHECK(call(r,178,3,(uint32_t[]){c,5000,1})==0);
    CHECK(call(r,178,3,(uint32_t[]){c,4096,1})==XR_NT_INVALID_PARAMETER);
    CHECK(call(r,178,3,(uint32_t[]){c,8192,0})==0);
    CHECK(call(r,171,1,(uint32_t[]){c})==0);
}
static void persist_tests(XrMemory *m){
    XrGuestPages *p=xr_pages_create(m,0x600000,0x10000);uint32_t a=0,b=0,size=0;
    CHECK(p&&xr_pages_alloc(p,0,5000,4096,true,&a,NULL));
    if(!p||!a){xr_pages_destroy(p);return;}
    CHECK(xr_guest_store(m,a,4,0x1234abcd));
    CHECK(!xr_pages_mark_persistent(p,a+4096,4096,true));
    CHECK(xr_pages_mark_persistent(p,a,5000,true));
    CHECK(xr_pages_request_reboot(p));xr_pages_destroy(p);
    p=xr_pages_create(m,0x600000,0x10000);CHECK(p!=NULL);if(!p)return;
    CHECK(xr_pages_allocation_info(p,a,&size)&&size==8192&&load(m,a,4)==0x1234abcd);
    CHECK(xr_pages_alloc(p,0,4096,4096,true,&b,NULL)&&b!=a);
    CHECK(xr_pages_mark_persistent(p,a,8192,false)&&xr_pages_request_reboot(p));
    xr_pages_destroy(p);p=xr_pages_create(m,0x600000,0x10000);CHECK(p!=NULL);if(!p)return;
    CHECK(!xr_pages_allocation_info(p,a,&size));
    CHECK(xr_pages_alloc(p,0,8192,4096,true,&b,NULL)&&b==a&&load(m,b,4)==0);
    xr_pages_destroy(p);
}
static void irp_file_tests(XrImports *r){
    XrMemory *m=r->memory;
    CHECK(call(r,65,6,(uint32_t[]){0,0,0,2,0,0x7d00})==0);
    uint32_t dev=load(m,0x7d00,4);if(!dev)return;
    CHECK(xr_nt_device_bind_file(r->nt,m,dev,"D:\\xr-kernel-file-test.txt",XR_FILE_READ)==0);
    CHECK(xr_ke_initialize_event(r->nt,0x7d10,true,false)==0);
    CHECK(xr_guest_store(m,0x7d30,8,2));
    uint32_t a[]={2,dev,0x7d40,4,0x7d30,0x7d10,0x7d20};
    uint32_t irp=call(r,62,7,a);CHECK(irp!=0);
    if(irp){
        CHECK(load(m,irp,2)==6&&load(m,irp+XR_IRP_STATUS,4)==XR_IO_PENDING);
        CHECK(call(r,359,1,(uint32_t[]){irp})==0);
        XrImportFrame f={.esp=0x1000,.edx=irp};
        CHECK(xr_import_dispatch_ecx(r,86,&f,dev)&&f.eax==0&&f.esp==0x1000);
        CHECK(load(m,0x7d20,4)==0&&load(m,0x7d24,4)==4);
        CHECK(!memcmp(xr_ram_span(m,0x7d40,4),"st12",4));
        int64_t poll=0;CHECK(xr_ke_wait_for_single_object(r->nt,0x7d10,&poll)==0);
        CHECK(!xr_pages_allocation_info(r->pages,irp,&dev));dev=load(m,0x7d00,4);
    }
    CHECK(call(r,85,5,(uint32_t[]){2,dev,0x7d40,4,0x7d30})==0);
    CHECK(call(r,84,8,(uint32_t[]){0x24800,dev,0,0,0x7d40,4,0x7d50,0})==0&&load(m,0x7d50,4)==4);
    irp=call(r,62,7,a);CHECK(irp!=0);
    if(irp)CHECK(call(r,74,2,(uint32_t[]){dev,irp})==XR_IO_INVALID_REQUEST&&load(m,0x7d20,4)==XR_IO_INVALID_REQUEST);
    CHECK(xr_ke_remove_event(r->nt,0x7d10)==0);
    CHECK(call(r,68,1,(uint32_t[]){dev})==0);
}
static void nt_tests(XrImports *r,const char *root){
    XrMemory *m=r->memory;char path[512];snprintf(path,sizeof path,"%s/xr-kernel-file-test.txt",root);
    XrHandle h=0;CHECK(xr_nt_create_file(r->nt,"T:\\xr-kernel-file-test.txt",XR_FILE_READ|XR_FILE_WRITE,XR_FILE_OVERWRITE_IF,&h)==0);
    if(!h)return;
    size_t done=0;CHECK(xr_nt_write_file(r->nt,h,"test1234",8,NULL,&done)==0&&done==8);
    CHECK(call(r,211,5,(uint32_t[]){h,0x5000,0x5100,24,5})==0&&load(m,0x5108,8)==8&&load(m,0x5004,4)==24);
    CHECK(xr_guest_store(m,0x5200,8,2));
    CHECK(call(r,226,5,(uint32_t[]){h,0x5000,0x5200,8,14})==0);
    CHECK(call(r,197,3,(uint32_t[]){h,0x5300,2})==0);XrHandle dup=(XrHandle)load(m,0x5300,4);
    CHECK(call(r,211,5,(uint32_t[]){dup,0x5000,0x5100,8,14})==0&&load(m,0x5100,8)==2);
    char buf[2];CHECK(xr_nt_read_file(r->nt,dup,buf,2,NULL,&done)==0&&done==2&&!memcmp(buf,"st",2));
    CHECK(call(r,211,5,(uint32_t[]){h,0x5000,0x5100,8,14})==0&&load(m,0x5100,8)==4);
    XrVolumeInfo info;uint32_t volume=xr_nt_volume_info(r->nt,h,&info);
    if(report)fprintf(report,"volume_status=%08x\n",volume);
    CHECK(volume==0&&info.total>0&&info.available<=info.total);
    CHECK(call(r,200,10,(uint32_t[]){h,0,0,0,0x5000,0x90028,0,0,0,0})==0&&load(m,0x5004,4)==0);
    CHECK(call(r,200,10,(uint32_t[]){h,0,0,0,0x5000,0x9003c,0,0,0x5100,2})==0&&load(m,0x5100,2)==0&&load(m,0x5004,4)==2);
    CHECK(call(r,200,10,(uint32_t[]){h,0,0,0,0x5000,0x9003c,0,0,0x5100,1})==XR_NT_BUFFER_TOO_SMALL);
    CHECK(call(r,200,10,(uint32_t[]){h,0,0,0,0x5000,0x1234,0,0,0,0})==XR_NT_NOT_SUPPORTED);
    CHECK(call(r,252,1,(uint32_t[]){1})==0&&call(r,253,2,(uint32_t[]){0,0})==0);
    CHECK(call(r,44,2,(uint32_t[]){7,0x5100})==7&&load(m,0x5100,1)==7);
    CHECK(call(r,44,2,(uint32_t[]){32,0x5100})==0&&load(m,0x5100,1)==7);
    if(!volume)CHECK(info.available<=info.total);
    CHECK(call(r,218,5,(uint32_t[]){h,0x5000,0x5100,8,4})==0&&load(m,0x5100,4)==7&&load(m,0x5104,4)==0);
    CHECK(call(r,218,5,(uint32_t[]){h,0x5000,0x5100,24,3})==volume);
    CHECK(call(r,211,5,(uint32_t[]){h,0x5000,0x5100,56,34})==0&&load(m,0x5128,8)==8);
    CHECK(call(r,246,3,(uint32_t[]){h,xr_kernel_data_type(m,71),0x5304})==0);
    uint32_t obj=(uint32_t)load(m,0x5304,4);CHECK(obj&&load(m,obj,4)==xr_kernel_data_type(m,71));
    CHECK(xr_nt_close(r->nt,h)==0&&xr_nt_close(r->nt,dup)==0);
    XrHandle dir=0;CHECK(xr_nt_open_directory(r->nt,"T:\\",&dir)==0);
    const char *mask="XR-KERNEL-FILE-TEST.*";CHECK(xr_memory_write(m,0x5800,mask,strlen(mask)));string_desc(m,0x5840,0x5800,strlen(mask),strlen(mask));
    uint32_t dq[]={dir,0,0,0,0x5000,0x5900,64,1,0x5840,1};
    uint32_t ds=call(r,207,10,dq);if(report)fprintf(report,"dir_short=%08x\n",ds);CHECK(ds==XR_NT_BUFFER_TOO_SMALL);
    dq[6]=256;dq[9]=0;ds=call(r,207,10,dq);if(report)fprintf(report,"dir_query=%08x\n",ds);CHECK(ds==0&&load(m,0x5900+40,8)==8&&load(m,0x5900+60,4)==strlen("xr-kernel-file-test.txt"));
    CHECK(!memcmp(xr_ram_span(m,0x5900+64,strlen("xr-kernel-file-test.txt")),"xr-kernel-file-test.txt",strlen("xr-kernel-file-test.txt")));
    CHECK(call(r,207,10,dq)==XR_NT_NO_MORE_FILES);CHECK(call(r,207,10,dq)==XR_NT_NO_MORE_FILES);
    dq[9]=1;CHECK(call(r,207,10,dq)==0);CHECK(xr_nt_close(r->nt,dir)==0);
    irp_file_tests(r);
    XrHandle dvd=0;CHECK(xr_nt_create_file(r->nt,"D:\\xr-kernel-file-test.txt",XR_FILE_READ,XR_FILE_OPEN,&dvd)==0);
    CHECK(call(r,218,5,(uint32_t[]){dvd,0x5000,0x5100,8,4})==0&&load(m,0x5100,4)==2&&load(m,0x5104,4)==3);
    CHECK(call(r,196,10,(uint32_t[]){dvd,0,0,0,0x5000,0x24800,0,0,0x5100,4})==0&&load(m,0x5100,4)==1);
    CHECK(call(r,196,10,(uint32_t[]){dvd,0,0,0,0x5000,0xffffffff,0,0,0x5100,4})==XR_NT_NOT_SUPPORTED);
    CHECK(xr_nt_close(r->nt,dvd)==0);
    CHECK(xr_nt_dereference_object(r->nt,m,obj)==0&&load(m,obj,4)==0);
    const char *guest="T:\\xr-kernel-file-test.txt";size_t len=strlen(guest);
    CHECK(xr_memory_write(m,0x5500,guest,len));string_desc(m,0x5600,0x5500,len,len);
    CHECK(xr_guest_store(m,0x5610,4,0)&&xr_guest_store(m,0x5614,4,0x5600)&&xr_guest_store(m,0x5618,4,0));
    CHECK(call(r,210,2,(uint32_t[]){0x5610,0x5700})==0&&load(m,0x5728,8)==8&&load(m,0x5720,8)==4096);
    CHECK(call(r,210,2,(uint32_t[]){0x5610,0xffffffff})==XR_NT_INVALID_PARAMETER);
    CHECK(xr_guest_store(m,0x5500,1,'D'));CHECK(call(r,195,1,(uint32_t[]){0x5610})==XR_NT_ACCESS_DENIED);
    CHECK(xr_guest_store(m,0x5500,1,'T'));CHECK(call(r,195,1,(uint32_t[]){0x5610})==0);
    CHECK(call(r,210,2,(uint32_t[]){0x5610,0x5700})==XR_NT_NAME_NOT_FOUND);
}
static void error_telemetry_tests(XrImports *r,const char *root){
    char path[512],line[1024];snprintf(path,sizeof path,"%s/xr-kernel-error-contract.log",root);
    FILE *f=fopen(path,"w");CHECK(f!=NULL);if(!f)return;
    CHECK(xr_telemetry_begin(f));
    CHECK(call(r,277,1,(uint32_t[]){0x6040})==0);
    CHECK(call(r,294,1,(uint32_t[]){0x6040})==0);
    XrImportFrame frame={.esp=0x1000,.edx=0xabcdef};
    CHECK(xr_guest_store(r->memory,0x1000,4,0));
    CHECK(xr_import_dispatch_ecx(r,277,&frame,0x12345678)&&frame.eax==XR_NT_INVALID_PARAMETER);
    CHECK(xr_guest_store(r->memory,0x6800,4,0)&&xr_guest_store(r->memory,0x6804,4,8192));
    CHECK(call(r,184,5,(uint32_t[]){0x6800,0,0x6804,0x800000,4})==XR_NT_NOT_SUPPORTED);
    CHECK(call(r,166,5,(uint32_t[]){4096,0,0xffffffff,4096,0x604})==0);
    CHECK(call(r,190,9,(uint32_t[]){0x6a60,0x00100001,0x6a50,0x6a90,0,0x80,3,XR_FILE_OPEN_IF,0x00801021})==XR_NT_NOT_SUPPORTED);
    xr_telemetry_end();fclose(f);f=fopen(path,"r");CHECK(f!=NULL);if(!f)return;
    bool cs=false,vm=false,alloc=false,create=false;while(fgets(line,sizeof line,f)){
        if(strstr(line,"kernel_error ordinal=277")&&strstr(line,"ecx=12345678 edx=00abcdef")&&strstr(line,"arg0=00000000"))cs=true;
        if(strstr(line,"kernel_error ordinal=184")&&strstr(line,"arg3=00800000 arg4=00000004")&&strstr(line,"vm_valid=3 vm_base=00000000 vm_size=00002000"))vm=true;
        if(strstr(line,"kernel_error ordinal=166")&&strstr(line,"result_kind=null_pointer")&&strstr(line,"arg4=00000604"))alloc=true;
        if(strstr(line,"kernel_error ordinal=190")&&strstr(line,"arg_valid=1ff")&&strstr(line,"arg6=00000003 arg7=00000003 arg8=00801021"))create=true;
    }
    fclose(f);CHECK(cs&&vm&&alloc&&create);
}
int main(void){
    WHBProcInit();if(!WHBMountSdCard()){WHBProcShutdown();return 2;}
    const char *root=WHBGetSdCardMountPath();char path[512];snprintf(path,sizeof path,"%s/xr-kernel-data-contract.txt",root);report=fopen(path,"w");
    XrMemory m={0};CHECK(xr_memory_init(&m));
    if(m.ram){data_tests(&m);XrGuestPages *pages=xr_pages_create(&m,0x200000,0x200000);XrMounts mounts={root,root,root,root};XrNt *nt=xr_nt_create(&mounts);
        CHECK(nt&&pages);if(nt&&pages){XrImports r={&m,nt,pages};key_file_tests(&r,root);reference_tests(&r);link_tests(&r);namespace_tests(&r);backup_root_tests(&r,root);directory_create_tests(&r,root);regular_create_tests(&r,root);partition0_tests(&r,root);page_tests(&r);protection_tests(&r);vm_tests(&r);gpu_tests(&r);rtl_tests(&r);critical_tests(&r);timer_tests(&r);device_tests(&r);nt_tests(&r,root);error_telemetry_tests(&r,root);}
        xr_nt_destroy(nt);xr_pages_destroy(pages);persist_tests(&m);xr_memory_shutdown(&m);}
    if(report){fprintf(report,"checks=%u\nfail=%u\n",checks,failed);fclose(report);}WHBUnmountSdCard();WHBProcShutdown();return failed?1:0;
}
