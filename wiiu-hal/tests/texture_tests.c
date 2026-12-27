#include "hal/texture_bytes.h"
#include <string.h>
#include <stdio.h>
#define CHECK(c) do { if(!(c)){printf("texture test failed at %d\n",__LINE__);return 1;} } while(0)
int main(void){
    CHECK(hal_tex_selftest());
    HalTexLayout l;
    CHECK(hal_tex_layout(HAL_TEX_BC1,5,7,&l)&&l.columns==2&&l.rows==2&&l.row_bytes==16);
    CHECK(hal_tex_layout(HAL_TEX_BC2,1,1,&l)&&l.row_bytes==16&&l.rows==1);
    CHECK(hal_tex_layout(HAL_TEX_BC3,16,16,&l)&&l.row_bytes==64&&l.rows==4);
    CHECK(!hal_tex_layout(HAL_TEX_BC3,0,16,&l));
    CHECK(!hal_tex_layout(HAL_TEX_RGBA8,8193,16,&l));
    uint8_t src[48],dst[64];for(unsigned i=0;i<sizeof src;i++)src[i]=(uint8_t)i;
    memset(dst,0xcd,sizeof dst);
    HalTexImage image={HAL_TEX_BC1,5,7,src,48,24};
    CHECK(hal_tex_copy_linear(&image,dst,sizeof dst,32));
    CHECK(!memcmp(src,dst,16)&&!memcmp(src+24,dst+32,16)&&dst[16]==0xcd);
    image.length=39;memset(dst,0xcd,sizeof dst);
    CHECK(!hal_tex_copy_linear(&image,dst,sizeof dst,32)&&dst[0]==0xcd);
    uint8_t bgra[8]={3,2,1,4,30,20,10,40},rgba[8]={0};
    image=(HalTexImage){HAL_TEX_BGRA8,2,1,bgra,sizeof bgra,0};
    CHECK(hal_tex_copy_linear(&image,rgba,sizeof rgba,8));
    const uint8_t wanted[8]={1,2,3,4,10,20,30,40};
    CHECK(!memcmp(rgba,wanted,8));
    image.format=HAL_TEX_RGBA8;CHECK(hal_tex_copy_linear(&image,rgba,sizeof rgba,8)&&!memcmp(rgba,bgra,8));
    return 0;
}
