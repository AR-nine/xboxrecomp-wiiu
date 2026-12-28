#include "xr_imports.h"
#include <stdlib.h>
#include <string.h>
#define BUFFER_OVERFLOW UINT32_C(0x80000005)
typedef struct {uint32_t len,cap,buf;} Str;
static bool get(XrMemory *m,uint32_t p,unsigned n,uint64_t *v){return p&&xr_ram_span(m,p,n)&&xr_guest_load(m,p,n,v);}
static bool read_str(XrMemory *m,uint32_t addr,Str *s){
    uint64_t a,b,c;if(!addr||!xr_ram_span(m,addr,8)||!get(m,addr,2,&a)||!get(m,addr+2,2,&b)||!get(m,addr+4,4,&c)||a>b)return false;
    *s=(Str){(uint32_t)a,(uint32_t)b,(uint32_t)c};return !s->len||(s->buf&&xr_ram_span(m,s->buf,s->len));
}
static void write_str(XrMemory *m,uint32_t a,Str s){xr_guest_store(m,a,2,s.len);xr_guest_store(m,a+2,2,s.cap);xr_guest_store(m,a+4,4,s.buf);}
static const uint16_t extended[32]={0x20ac,0x81,0x201a,0x0192,0x201e,0x2026,0x2020,0x2021,0x02c6,0x2030,0x0160,0x2039,0x0152,0x8d,0x017d,0x8f,0x90,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,0x02dc,0x2122,0x0161,0x203a,0x0153,0x9d,0x017e,0x0178};
static uint16_t cp_to_u(uint8_t c){return c>=0x80&&c<0xa0?extended[c-0x80]:c;}
static uint8_t u_to_cp(uint16_t c){
    if(c<0x80||(c>=0xa0&&c<=0xff))return (uint8_t)c;
    for(unsigned i=0;i<32;i++)if(extended[i]==c)return (uint8_t)(0x80+i);
    return '?';
}
static uint16_t fold(uint16_t c){
    if((c>='A'&&c<='Z')||(c>=0xc0&&c<=0xde&&c!=0xd7))return c+0x20;
    switch(c){case 0x0152:case 0x0160:case 0x017d:return c+1;case 0x0178:return 0xff;default:return c;}
}
static uint32_t convert(XrImports *r,const uint32_t *a,bool wide){
    XrMemory *m=r->memory;Str src,dst={0};if(a[2]>1||!read_str(m,a[1],&src)||!a[0]||!xr_ram_span(m,a[0],8)||(!wide&&(src.len&1)))return XR_NT_INVALID_PARAMETER;
    unsigned in=wide?src.len:src.len/2;
    unsigned cap=wide?(in+1)*2:in+1;
    if(cap>UINT16_MAX)return XR_NT_INVALID_PARAMETER;
    uint8_t *tmp=calloc(1,cap);if(!tmp)return XR_NT_NO_MEMORY;
    const uint8_t *p=src.len?xr_ram_span(m,src.buf,src.len):NULL;unsigned outlen=0;
    for(unsigned i=0;i<in;i++){
        if(wide){uint16_t c=cp_to_u(p[i]);tmp[outlen++]=(uint8_t)c;tmp[outlen++]=(uint8_t)(c>>8);}
        else{uint16_t c=(uint16_t)p[2*i]|(uint16_t)p[2*i+1]<<8;
            if(c>=0xd800&&c<=0xdbff&&i+1<in){uint16_t next=(uint16_t)p[2*i+2]|(uint16_t)p[2*i+3]<<8;if(next>=0xdc00&&next<=0xdfff)i++;}
            tmp[outlen++]=u_to_cp(c);}
    }
    unsigned used=outlen+(wide?2:1);uint32_t status=XR_NT_OK;
    if(a[2]){if(!xr_pages_alloc_pool(r->pages,cap,&dst.buf))status=XR_NT_NO_MEMORY;else dst.cap=cap;}
    else if(!read_str(m,a[0],&dst))status=XR_NT_INVALID_PARAMETER;
    else if(dst.cap<used)status=BUFFER_OVERFLOW;
    else if(!dst.buf||!xr_ram_span(m,dst.buf,used))status=XR_NT_INVALID_PARAMETER;
    if(!status){
        if(!xr_memory_ram_write(m,dst.buf,tmp,used)){status=XR_NT_INVALID_PARAMETER;if(a[2])xr_pages_free_pool(r->pages,dst.buf);}
        else{dst.len=outlen;write_str(m,a[0],dst);}
    }
    free(tmp);return status;
}
static uint32_t dos_error(uint32_t status){
    switch(status){
    case 0:return 0;case 0xc000000d:return 87;case 0xc0000017:return 8;
    case 0xc000009a:return 1450;case 0xc0000022:return 5;case 0xc0000034:case 0xc000000f:return 2;
    case 0xc000003a:return 3;case 0xc0000035:return 183;case 0xc0000011:return 38;case 0xc0000008:return 6;
    case 0xc0000002:return 120;case 0xc0000001:return 31;case 0x103:return 997;case 0x80000005:return 234;
    case 0x80000006:return 18;case 0xc00000bb:return 50;case 0xc0000120:return 1223;case 0xc0000021:return 1455;
    case 0x102:return 1460;case 0xc0000185:return 1117;
    default:return 317;
    }
}
static bool leap(unsigned y){return y%4==0&&(y%100!=0||y%400==0);}
static unsigned mdays(unsigned y,unsigned m){static const unsigned n[]={31,28,31,30,31,30,31,31,30,31,30,31};return n[m-1]+(m==2&&leap(y));}
static uint64_t days_before(unsigned y){
    uint64_t n=y-1601;return n*365+(y-1)/4-1600/4-((y-1)/100-1600/100)+(y-1)/400-1600/400;
}
#define DAY_TICKS UINT64_C(864000000000)
static bool from_fields(XrMemory *m,uint32_t input,uint32_t output){
    if(!input||!output||!xr_ram_span(m,input,16)||!xr_ram_span(m,output,8))return false;
    uint64_t f[8];for(unsigned i=0;i<8;i++)if(!get(m,input+2*i,2,f+i))return false;
    if(f[0]<1601||f[0]>32767||f[1]<1||f[1]>12||f[2]<1||f[2]>mdays((unsigned)f[0],(unsigned)f[1])||f[3]>23||f[4]>59||f[5]>59||f[6]>999)return false;
    uint64_t days=days_before((unsigned)f[0]);for(unsigned mo=1;mo<f[1];mo++)days+=mdays((unsigned)f[0],mo);days+=f[2]-1;
    if(days>INT64_MAX/DAY_TICKS)return false;
    uint64_t ticks=days*DAY_TICKS+((f[3]*3600+f[4]*60+f[5])*1000+f[6])*10000;
    return ticks<=INT64_MAX&&xr_guest_store(m,output,8,ticks);
}
static uint32_t to_fields(XrMemory *m,uint32_t input,uint32_t output){
    uint64_t t;if(!get(m,input,8,&t)||t>INT64_MAX||!output||!xr_ram_span(m,output,16))return XR_NT_INVALID_PARAMETER;
    uint64_t days=t/DAY_TICKS,rem=(t%DAY_TICKS)/10000;
    unsigned y=1601+(unsigned)(days/146097)*400;uint64_t left=days-days_before(y);
    while(left>=365u+leap(y)){left-=365u+leap(y);y++;}
    unsigned mo=1;while(left>=mdays(y,mo)){left-=mdays(y,mo);mo++;}
    uint16_t f[]={y,mo,(uint16_t)(left+1),(uint16_t)(rem/3600000),(uint16_t)((rem/60000)%60),(uint16_t)((rem/1000)%60),(uint16_t)(rem%1000),(uint16_t)((days+1)%7)};
    for(unsigned i=0;i<8;i++)xr_guest_store(m,output+i*2,2,f[i]);
    return XR_NT_OK;
}
uint32_t xr_rtl_import(XrImports *r,unsigned ord,const uint32_t *a){
    XrMemory *m=r->memory;Str x,y;uint64_t v;
    switch(ord){
    case 260:return convert(r,a,true);
    case 279:{
        if(!read_str(m,a[0],&x)||!read_str(m,a[1],&y)||x.len!=y.len)return 0;
        if(!x.len)return 1;
        const uint8_t *p=xr_ram_span(m,x.buf,x.len),*q=xr_ram_span(m,y.buf,y.len);
        for(unsigned i=0;i<x.len;i++){if(a[2]?fold(cp_to_u(p[i]))!=fold(cp_to_u(q[i])):p[i]!=q[i])return 0;}return 1;}
    case 286:case 287:
        if(!read_str(m,a[0],&x))return XR_NT_INVALID_PARAMETER;
        if(x.buf&&!xr_pages_free_pool(r->pages,x.buf))return XR_NT_INVALID_PARAMETER;
        write_str(m,a[0],(Str){0});return XR_NT_OK;
    case 290:{
        if(!a[0]||!xr_ram_span(m,a[0],8))return XR_NT_INVALID_PARAMETER;
        x=(Str){0};if(a[1]){
            for(unsigned i=0;i<65534u;i+=2){if(!get(m,a[1]+i,2,&v))return XR_NT_INVALID_PARAMETER;if(!v){x=(Str){i,i+2,a[1]};break;}}
            if(!x.buf)return XR_NT_INVALID_PARAMETER;}
        write_str(m,a[0],x);return XR_NT_OK;}
    case 301:return dos_error(a[0]);
    case 304:return from_fields(m,a[0],a[1]);
    case 305:return to_fields(m,a[0],a[1]);
    case 308:return convert(r,a,false);
    case 320:if(a[1]){void *p=a[0]?xr_ram_span(m,a[0],a[1]):NULL;if(!p)return XR_NT_INVALID_PARAMETER;memset(p,0,a[1]);}return XR_NT_OK;
    default:return XR_NT_NOT_SUPPORTED;
    }
}
