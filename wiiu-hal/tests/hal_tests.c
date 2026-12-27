#include "hal/endianness.h"
#include "hal/address_space.h"
#include "hal/display_state.h"
#include <stdio.h>
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while(0)
int main(void) {
    uint8_t b[16]={0};
    hal_store_le16(b+1,0x9876);
    CHECK(b[1]==0x76 && b[2]==0x98 && hal_load_le16(b+1)==0x9876);
    hal_store_le32(b+3,0x12345678);
    CHECK(b[3]==0x78 && b[6]==0x12 && hal_load_le32(b+3)==0x12345678);
    hal_store_le64(b+1,UINT64_C(0x123456789abcdef0));
    CHECK(b[1]==0xf0 && b[8]==0x12 && hal_load_le64(b+1)==UINT64_C(0x123456789abcdef0));
    hal_store_lef32(b+1,1.0f); CHECK(hal_load_le32(b+1)==0x3f800000 && hal_load_lef32(b+1)==1.0f);
    hal_store_lef64(b+1,-2.0); CHECK(hal_load_le64(b+1)==UINT64_C(0xc000000000000000) && hal_load_lef64(b+1)==-2.0);
    HalByteRegion r={b,sizeof b};
    CHECK(hal_region_span(r,15,1)==b+15);
    CHECK(!hal_region_span(r,15,2) && !hal_region_span(r,SIZE_MAX,1));

    HalAddressWindow window={0xfffffff0u,{b,sizeof b}};
    uint32_t n32=0;
    uint64_t n64=0;
    float f32=0;
    double f64=0;
    uint16_t n16=0;
    uint8_t n8=0;
    CHECK(hal_addr_write_u8(window,0xfffffff0u,0x7a));
    CHECK(hal_addr_read_u8(window,0xfffffff0u,&n8) && n8==0x7a);
    CHECK(hal_addr_write_u16(window,0xfffffff1u,0x1234) && b[1]==0x34 && b[2]==0x12);
    CHECK(hal_addr_read_u16(window,0xfffffff1u,&n16) && n16==0x1234);
    CHECK(hal_addr_write_u32(window,0xfffffff3u,0x89abcdef) && b[3]==0xef);
    CHECK(hal_addr_read_u32(window,0xfffffff3u,&n32) && n32==0x89abcdef);
    CHECK(hal_addr_write_u64(window,0xfffffff8u,UINT64_C(0xfedcba9876543210)));
    CHECK(hal_addr_read_u64(window,0xfffffff8u,&n64) && n64==UINT64_C(0xfedcba9876543210));
    CHECK(hal_addr_write_f32(window,0xfffffff1u,1.25f));
    CHECK(hal_addr_read_f32(window,0xfffffff1u,&f32) && f32==1.25f);
    CHECK(hal_addr_write_f64(window,0xfffffff3u,-4.25));
    CHECK(hal_addr_read_f64(window,0xfffffff3u,&f64) && f64==-4.25);
    uint8_t before[16]; memcpy(before,b,sizeof before);
    CHECK(!hal_addr_write_u32(window,0xfffffffeu,0) && memcmp(before,b,sizeof b)==0);
    CHECK(!hal_addr_read_u32(window,0x0,&n32) && n32==0x89abcdef);
    CHECK(!hal_addr_read_u32(window,0xfffffff0u,NULL));

    HalDisplayState s=hal_display_init();
    HalFramePlan p=hal_display_plan(&s);
    CHECK(p.auxiliary_view && p.overlay && p.overlay_touch && p.player1==HAL_PAD_VPAD);
    CHECK(!hal_touch_event(&s,true,true,10,10).active);
    CHECK(!hal_touch_event(&s,true,false,0,0).active);
    CHECK(hal_touch_event(&s,true,true,10,10).pressed);
    CHECK(!hal_touch_event(&s,true,true,11,10).pressed);
    hal_display_mode(&s,HAL_TWO_PLAYER);
    p=hal_display_plan(&s);
    CHECK(!p.auxiliary_view && !p.overlay && !p.overlay_touch);
    CHECK(p.player1==HAL_PAD_KPAD && p.player2==HAL_PAD_VPAD && p.drc_view==HAL_VIEW_SECOND_PLAYER);
    CHECK(!hal_touch_event(&s,true,true,10,10).active);
    hal_display_mode(&s,HAL_SINGLE);
    CHECK(!hal_touch_event(&s,true,true,10,10).active);
    CHECK(!hal_touch_event(&s,false,false,0,0).active);
    CHECK(!hal_touch_event(&s,true,false,0,0).active);
    CHECK(hal_touch_event(&s,true,true,853,479).pressed);
    CHECK(hal_touch_event(&s,true,false,0,0).released);
    CHECK(!hal_touch_event(&s,true,true,854,480).active);
    puts("HAL tests passed");
    return 0;
}

