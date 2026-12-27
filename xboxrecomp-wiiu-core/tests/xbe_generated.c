#define RECOMP_GENERATED_CODE
#include "recomp_types.h"
/* Independently authored generated-style scalar instructions, not an XBE's
 * machine code or output from any protected title. */
void xr_test_generated_entry(void){
    eax=MEM32(0x12001);MEM16(0x12002)+=1;
    MEM32(0x12007)=MEM32(0x12001);
    MEM32(0x12007)^=0x10u;
    unsigned a=0x12010;MEM8(a++)=255;ebx=MEM8(0x12010)++;
    MEMF(0x12013)=1.25f;MEMF(0x12013)*=2;
    MEM64(0x12019)=UINT64_C(0x0102030405060708);
    MEMD(0x12023)=3.5;
    PUSH32(esp,eax);POP32(esp,esi);
    PUSH32(esp,0xabcdef01u);RECOMP_ICALL(MEM32(0x12080));
    edi=eax;
    PUSH32(esp,0xabcdef02u);ICALL(0x11004);
    ecx=MEM32(XBOX_FS_BASE+0x18);
    esp+=4;
}
void xr_test_generated_callee(void){eax=0x13579bdf;esp+=4;}
