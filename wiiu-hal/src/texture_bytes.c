#include "hal/texture_bytes.h"
#include <string.h>
static bool fits(size_t len,size_t pitch,size_t rows,size_t row_bytes){
    return rows && pitch>=row_bytes && len>=row_bytes && (rows-1)<=(len-row_bytes)/pitch;
}
bool hal_tex_layout(HalTexFormat f,unsigned width,unsigned height,HalTexLayout *o){
    if(!o||!width||!height||width>8192||height>8192)return false;
    HalTexLayout l={width,height,4,0};
    switch(f){
        case HAL_TEX_BGRA8:case HAL_TEX_RGBA8:break;
        case HAL_TEX_BC1:case HAL_TEX_BC2:case HAL_TEX_BC3:
            l.columns=((size_t)width+3)/4;l.rows=((size_t)height+3)/4;
            l.bytes_per_unit=f==HAL_TEX_BC1?8:16;break;
        default:return false;
    }
    l.row_bytes=l.columns*l.bytes_per_unit;
    *o=l;return true;
}
/* Decode guest block rows directly into a pitched RGBA8 mip. All
 * endpoints and selector bit fields are little endian, including BC3's
 * six-byte alpha selector stream. Never read beyond the final block. */
bool hal_tex_expand_bc(const HalTexImage *src,void *dst,size_t length,size_t pitch){
    HalTexLayout l;
    if(!src||!src->data||!dst||src->format<HAL_TEX_BC1||
       !hal_tex_layout(src->format,src->width,src->height,&l))return false;
    size_t step=src->row_bytes?src->row_bytes:l.row_bytes;
    if(!fits(src->length,step,l.rows,l.row_bytes)||!fits(length,pitch,src->height,4u*src->width))return false;
    for(unsigned by=0;by<l.rows;by++)for(unsigned bx=0;bx<l.columns;bx++){
        const uint8_t *b=(const uint8_t *)src->data+by*step+bx*l.bytes_per_unit;
        const uint8_t *c=b+l.bytes_per_unit-8;
        unsigned a=c[0]|(c[1]<<8),z=c[2]|(c[3]<<8);
        bool punch=src->format==HAL_TEX_BC1&&a<=z;
        uint8_t rgba[4][4]={{0}};
        for(unsigned j=0;j<3;j++){
            unsigned shift=j==0?11:j==1?5:0,mask=j==1?63:31;
            unsigned u=(a>>shift)&mask,v=(z>>shift)&mask;
            if(j==1){u=(u<<2)|(u>>4);v=(v<<2)|(v>>4);}
            else{u=(u<<3)|(u>>2);v=(v<<3)|(v>>2);}
            rgba[0][j]=u;rgba[1][j]=v;
            rgba[2][j]=punch?(u+v)/2:(2*u+v)/3;
            rgba[3][j]=punch?0:(u+2*v)/3;
        }
        for(unsigned i=0;i<4;i++)rgba[i][3]=punch&&i==3?0:255;
        uint8_t alpha[8]={b[0],b[1],0,0,0,0,0,255};
        if(src->format==HAL_TEX_BC3){
            unsigned n=b[0]>b[1]?7:5;
            for(unsigned i=1;i<n;i++)alpha[i+1]=((n-i)*b[0]+i*b[1])/n;
        }
        /* Keep the table in native word order. memcpy also supports
         * unaligned guest rows and leaves pitch padding untouched. */
        uint32_t palette[4];
        memcpy(palette,rgba,sizeof palette);
        unsigned cols=src->width-4*bx,rows=src->height-4*by;
        if(cols>4)cols=4;
        if(rows>4)rows=4;
        for(unsigned y=0;y<rows;y++){
            uint8_t *row=(uint8_t *)dst+(4*by+y)*pitch+16*bx;
            unsigned bits=c[4+y];
            uint32_t pixels[4]={palette[bits&3],palette[(bits>>2)&3],
                                palette[(bits>>4)&3],palette[bits>>6]};
            uint8_t *out=(uint8_t *)pixels;
            if(src->format==HAL_TEX_BC2){
                unsigned v=b[2*y]|(b[2*y+1]<<8);
                for(unsigned x=0;x<4;x++)out[x*4+3]=17*((v>>(4*x))&15);
            }else if(src->format==HAL_TEX_BC3){
                unsigned k=2+3*(y/2);
                unsigned v=(b[k]|(b[k+1]<<8)|(b[k+2]<<16))>>(12*(y&1));
                for(unsigned x=0;x<4;x++)out[x*4+3]=alpha[(v>>(3*x))&7];
            }
            if(cols==4)memcpy(row,pixels,16);
            else memcpy(row,pixels,cols*4);
        }
    }
    return true;
}
bool hal_tex_copy_linear(const HalTexImage *src,void *dest,size_t dest_length,size_t dest_row_bytes){
    HalTexLayout l;
    if(!src||!src->data||!dest||!hal_tex_layout(src->format,src->width,src->height,&l))return false;
    size_t source_pitch=src->row_bytes?src->row_bytes:l.row_bytes;
    if(!fits(src->length,source_pitch,l.rows,l.row_bytes)||!fits(dest_length,dest_row_bytes,l.rows,l.row_bytes))return false;
    const uint8_t *s=src->data;uint8_t *d=dest;
    if(src->format!=HAL_TEX_BGRA8&&source_pitch==l.row_bytes&&dest_row_bytes==l.row_bytes){
        memcpy(d,s,l.rows*l.row_bytes);
        return true;
    }
    for(size_t y=0;y<l.rows;y++){
        if(src->format==HAL_TEX_BGRA8){
            for(size_t x=0;x<l.columns;x++){
                d[x*4+0]=s[x*4+2];d[x*4+1]=s[x*4+1];d[x*4+2]=s[x*4+0];d[x*4+3]=s[x*4+3];
            }
        }else memcpy(d,s,l.row_bytes); /* BC is a byte stream, not CPU words. */
        if(y+1<l.rows){s+=source_pitch;d+=dest_row_bytes;}
    }return true;
}
static bool pow2(unsigned x){return x&&!(x&(x-1));}
bool hal_tex_morton_offset(unsigned w,unsigned h,unsigned x,unsigned y,size_t *out){
    if(!out||!pow2(w)||!pow2(h)||w>8192||h>8192||x>=w||y>=h)return false;
    size_t result=0,dst=1;
    for(unsigned b=1;b<w||b<h;b<<=1){
        if(b<w){if(x&b)result|=dst;dst<<=1;}
        if(b<h){if(y&b)result|=dst;dst<<=1;}
    }
    *out=result;return true;
}
bool hal_tex_copy_morton(const HalTexImage *src,void *dest,size_t len,size_t pitch){
    HalTexLayout l;
    if(!src||!src->data||!dest||!hal_tex_layout(src->format,src->width,src->height,&l)||
       (src->format!=HAL_TEX_RGBA8&&src->format!=HAL_TEX_BGRA8)||src->row_bytes||
       !pow2(src->width)||!pow2(src->height)||src->length<l.rows*l.row_bytes||!fits(len,pitch,l.rows,l.row_bytes))return false;
    const uint8_t *s=src->data;uint8_t *d=dest;
    /* Increment compact Morton coordinates directly (avoid per-pixel bit loop). */
    size_t xm=0,ym=0,bit=1;
    for(unsigned b=1;b<src->width||b<src->height;b<<=1){
        if(b<src->width){xm|=bit;bit<<=1;}if(b<src->height){ym|=bit;bit<<=1;}
    }
    size_t yi=0;
    for(unsigned y=0;y<src->height;y++){
        size_t xi=0;
        for(unsigned x=0;x<src->width;x++){
            const uint8_t *p=s+(xi|yi)*4;uint8_t *q=d+(size_t)y*pitch+x*4;
            if(src->format==HAL_TEX_BGRA8){q[0]=p[2];q[1]=p[1];q[2]=p[0];q[3]=p[3];}else memcpy(q,p,4);
            xi=(xi-xm)&xm;
        }
        yi=(yi-ym)&ym;
    }
    return true;
}
bool hal_tex_selftest(void){
    HalTexLayout l;
    if(!hal_tex_layout(HAL_TEX_BC1,5,7,&l)||l.rows!=2||l.columns!=2||l.row_bytes!=16)return false;
    uint8_t src[48],dst[64];for(unsigned i=0;i<sizeof src;i++)src[i]=(uint8_t)i;
    memset(dst,0xcd,sizeof dst);
    HalTexImage image={HAL_TEX_BC1,5,7,src,sizeof src,24};
    if(!hal_tex_copy_linear(&image,dst,sizeof dst,32)||memcmp(src,dst,16)||memcmp(src+24,dst+32,16)||dst[16]!=0xcd)return false;
    image.length=39;
    if(hal_tex_copy_linear(&image,dst,sizeof dst,32))return false;
    const uint8_t bgra[4]={3,2,1,4},rgba[4]={1,2,3,4};
    image=(HalTexImage){HAL_TEX_BGRA8,1,1,bgra,sizeof bgra,0};
    if(!hal_tex_copy_linear(&image,dst,sizeof dst,4)||memcmp(dst,rgba,4))return false;
    uint8_t morton[32]={0};
    for(unsigned y=0;y<2;y++)for(unsigned x=0;x<4;x++){
        size_t o;if(!hal_tex_morton_offset(4,2,x,y,&o))return false;
        morton[o*4]=(uint8_t)(10*y+x);
    }
    image=(HalTexImage){HAL_TEX_RGBA8,4,2,morton,sizeof morton,0};
    if(!hal_tex_copy_morton(&image,dst,sizeof dst,24))return false;
    for(unsigned y=0;y<2;y++)for(unsigned x=0;x<4;x++)if(dst[y*24+x*4]!=(10*y+x))return false;
    size_t o;return hal_tex_morton_offset(8,2,4,1,&o)&&o==10;
}
