#include "xr_cafe_platform.h"
#include "xr_nt.h"
#include <cstring>
#define XR_RECOMP_THREAD_SLOT OS_THREAD_SPECIFIC_10
#include "xr_guest_ref.hpp"
extern "C" int external_guest_ref_check(void){
    XrMemory mem{};if(!xr_memory_init(&mem))return 0;
    XrGuestPages *pages=xr_pages_create(&mem,0x200000,0x200000);
    XrGuestThread t{};
    bool ok=pages&&xr_thread_guest_init(&t,&mem,pages,65536,0,0,0)&&xr_guest_attach(&t,OS_THREAD_SPECIFIC_10);
    if(ok){
        XR_MEM32(0x1001)=0x12345678u;XR_MEM16(0x1002)+=1;
        XR_MEM32(0x1007)=XR_MEM32(0x1001);
        XR_MEM32(0x1007)^=0x10;
        unsigned a=0x1010;XR_MEM8(a++)=255;unsigned old=XR_MEM8(0x1010)++;
        XR_MEMF(0x1013)=1.25f;XR_MEMF(0x1013)*=2.f;
        XR_MEM64(0x1019)=UINT64_C(0x0102030405060708);
        XR_MEMD(0x1023)=3.5;
        uint8_t bytes[4]={};
        ok=xr_memory_read(&mem,0x1001,bytes,4)&&bytes[0]==0x78&&bytes[1]==0x57&&bytes[2]==0x34&&bytes[3]==0x12&&
            uint32_t(XR_MEM32(0x1007))==0x12345768u&&a==0x1011&&old==255&&uint8_t(XR_MEM8(0x1010))==0&&
            float(XR_MEMF(0x1013))==2.5f&&uint64_t(XR_MEM64(0x1019))==UINT64_C(0x0102030405060708)&&double(XR_MEMD(0x1023))==3.5;
        ok=xr_guest_detach(&t,OS_THREAD_SPECIFIC_10)&&ok;
    }
    xr_thread_guest_destroy(&t);xr_pages_destroy(pages);xr_memory_shutdown(&mem);return ok?1:0;
}
extern "C" int external_cpp_check(void){
    XrNt *nt=xr_nt_create_app_mounts("sd:/wiiu/apps/xboxrecomp_wiiu");
    if(!nt)return 0;
    char path[256];bool ok=xr_nt_path(nt,"D:\\sample.bin",path,sizeof path,false)==XR_NT_OK&&
        std::strcmp(path,"sd:/wiiu/apps/xboxrecomp_wiiu/game/sample.bin")==0;
    xr_nt_destroy(nt);return ok?1:0;
}
