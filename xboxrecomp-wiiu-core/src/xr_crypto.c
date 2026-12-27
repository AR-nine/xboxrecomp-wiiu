/* Portable software SHA-1/HMAC/RC4 adapted from upstream kernel_crypto.c.
 * The public ABI is the upstream byte layout, not a native PPC structure:
 * SHA state/count are little-endian guest words, buffer is raw bytes. */
#include "xr_imports.h"
#include <string.h>

#define SHA_BYTES 92u
#define RC4_BYTES 258u
typedef struct {uint32_t state[5],count[2];uint8_t buf[64];} Sha;
static uint32_t rol(uint32_t x,unsigned n){return (x<<n)|(x>>(32-n));}
static uint32_t getle(const uint8_t *p){return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static void putle(uint8_t *p,uint32_t v){for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(v>>(8*i));}
static void wipe(void *p,size_t n){volatile uint8_t *b=p;while(n--)*b++=0;}
static uint8_t *span(XrMemory *m,uint32_t a,size_t n){return a?xr_ram_span(m,a,n):NULL;}
static bool readable(XrMemory *m,uint32_t a,uint32_t n){return !n||span(m,a,n)!=NULL;}
static void transform(uint32_t s[5],const uint8_t block[64]){
    uint32_t w[80];for(unsigned i=0;i<16;i++)w[i]=(uint32_t)block[4*i]<<24|(uint32_t)block[4*i+1]<<16|(uint32_t)block[4*i+2]<<8|block[4*i+3];
    for(unsigned i=16;i<80;i++)w[i]=rol(w[i-3]^w[i-8]^w[i-14]^w[i-16],1);
    uint32_t a=s[0],b=s[1],c=s[2],d=s[3],e=s[4];
    for(unsigned i=0;i<80;i++){
        uint32_t f,k;if(i<20){f=(b&c)|(~b&d);k=0x5a827999u;}
        else if(i<40){f=b^c^d;k=0x6ed9eba1u;}
        else if(i<60){f=(b&c)|(b&d)|(c&d);k=0x8f1bbcdcu;}
        else{f=b^c^d;k=0xca62c1d6u;}
        uint32_t t=rol(a,5)+f+e+k+w[i];e=d;d=c;c=rol(b,30);b=a;a=t;
    }
    s[0]+=a;s[1]+=b;s[2]+=c;s[3]+=d;s[4]+=e;
}
static void init(Sha *s){*s=(Sha){.state={0x67452301u,0xefcdab89u,0x98badcfeu,0x10325476u,0xc3d2e1f0u}};}
static void update(Sha *s,const uint8_t *in,uint32_t n){
    if(!n)return;
    unsigned off=(s->count[0]>>3)&63u;
    uint64_t total=((uint64_t)s->count[1]<<32)|s->count[0];total+=(uint64_t)n*8u;
    s->count[0]=(uint32_t)total;s->count[1]=(uint32_t)(total>>32);
    unsigned first=64-off;
    if(n>=first){
        memcpy(s->buf+off,in,first);transform(s->state,s->buf);in+=first;n-=first;
        while(n>=64){transform(s->state,in);in+=64;n-=64;}
        off=0;
    }
    if(n)memcpy(s->buf+off,in,n);
}
static void final(Sha *s,uint8_t digest[20]){
    uint8_t len[8],pad[64]={0x80};uint64_t bits=((uint64_t)s->count[1]<<32)|s->count[0];
    for(unsigned i=0;i<8;i++)len[i]=(uint8_t)(bits>>(56-8*i));
    unsigned off=(s->count[0]>>3)&63u;update(s,pad,off<56?56-off:120-off);update(s,len,8);
    for(unsigned i=0;i<20;i++)digest[i]=(uint8_t)(s->state[i/4]>>(24-8*(i%4)));
}
static void unpack(Sha *s,const uint8_t *p){
    for(unsigned i=0;i<5;i++)s->state[i]=getle(p+4*i);
    for(unsigned i=0;i<2;i++)s->count[i]=getle(p+20+4*i);
    memcpy(s->buf,p+28,64);
}
static void pack(uint8_t *p,const Sha *s){
    for(unsigned i=0;i<5;i++)putle(p+4*i,s->state[i]);
    for(unsigned i=0;i<2;i++)putle(p+20+4*i,s->count[i]);
    memcpy(p+28,s->buf,64);
}
static void hmac(const uint8_t *key,uint32_t kn,const uint8_t *d1,uint32_t n1,const uint8_t *d2,uint32_t n2,uint8_t result[20]){
    Sha s;uint8_t block[64]={0},inner[20];
    if(kn>64){init(&s);update(&s,key,kn);final(&s,block);}else if(kn)memcpy(block,key,kn);
    for(unsigned i=0;i<64;i++)block[i]^=0x36;
    init(&s);update(&s,block,64);update(&s,d1,n1);update(&s,d2,n2);final(&s,inner);
    for(unsigned i=0;i<64;i++)block[i]^=0x36^0x5c;
    init(&s);update(&s,block,64);update(&s,inner,20);final(&s,result);
    wipe(&s,sizeof s);wipe(block,sizeof block);wipe(inner,sizeof inner);
}
static void swap(uint8_t *a,uint8_t *b){uint8_t t=*a;*a=*b;*b=t;}
/* No host crypto handles or key material are used. All input/output buffers
 * are bounded guest RAM, and outputs are written only after validation. */
uint32_t xr_crypto_import(XrMemory *m,unsigned ord,const uint32_t *a){
    Sha s;uint8_t *p=NULL,*out=NULL,digest[20];
    switch(ord){
    case 335:
        if(!(p=span(m,a[0],SHA_BYTES)))return XR_NT_INVALID_PARAMETER;
        init(&s);pack(p,&s);wipe(&s,sizeof s);return XR_NT_OK;
    case 336:
        if(!(p=span(m,a[0],SHA_BYTES))||!readable(m,a[1],a[2]))return XR_NT_INVALID_PARAMETER;
        unpack(&s,p);update(&s,span(m,a[1],a[2]),a[2]);pack(p,&s);wipe(&s,sizeof s);return XR_NT_OK;
    case 337:
        if(!(p=span(m,a[0],SHA_BYTES))||!(out=span(m,a[1],20)))return XR_NT_INVALID_PARAMETER;
        unpack(&s,p);final(&s,digest);pack(p,&s);memcpy(out,digest,20);wipe(&s,sizeof s);wipe(digest,sizeof digest);return XR_NT_OK;
    case 338:{
        if(!(p=span(m,a[0],RC4_BYTES))||!a[1]||!readable(m,a[2],a[1]))return XR_NT_INVALID_PARAMETER;
        const uint8_t *key=span(m,a[2],a[1]);uint8_t state[RC4_BYTES];unsigned j=0;
        for(unsigned i=0;i<256;i++)state[i]=(uint8_t)i;
        for(unsigned i=0;i<256;i++){j=(j+state[i]+key[i%a[1]])&255u;swap(state+i,state+j);}
        state[256]=state[257]=0;memcpy(p,state,sizeof state);wipe(state,sizeof state);return XR_NT_OK;}
    case 339:{
        if(!(p=span(m,a[0],RC4_BYTES))||!readable(m,a[2],a[1]))return XR_NT_INVALID_PARAMETER;
        uint8_t state[RC4_BYTES];memcpy(state,p,sizeof state);uint8_t *data=span(m,a[2],a[1]);unsigned i=state[256],j=state[257];
        for(uint32_t k=0;k<a[1];k++){i=(i+1)&255u;j=(j+state[i])&255u;swap(state+i,state+j);data[k]^=state[(state[i]+state[j])&255u];}
        state[256]=(uint8_t)i;state[257]=(uint8_t)j;memcpy(p,state,sizeof state);wipe(state,sizeof state);return XR_NT_OK;}
    case 340:
        if(!readable(m,a[0],a[1])||!readable(m,a[2],a[3])||!readable(m,a[4],a[5])||!(out=span(m,a[6],20)))return XR_NT_INVALID_PARAMETER;
        hmac(span(m,a[0],a[1]),a[1],span(m,a[2],a[3]),a[3],span(m,a[4],a[5]),a[5],digest);
        memcpy(out,digest,20);wipe(digest,sizeof digest);return XR_NT_OK;
    case 346: /* odd parity in the low bit of each DES key byte */
        if(!readable(m,a[0],a[1]))return XR_NT_INVALID_PARAMETER;
        p=span(m,a[0],a[1]);for(uint32_t i=0;i<a[1];i++){uint8_t v=p[i]&0xfeu;unsigned parity=1;for(unsigned j=1;j<8;j++)parity^=(v>>j)&1u;p[i]=v|(uint8_t)parity;}
        return XR_NT_OK;
    default:return XR_NT_NOT_SUPPORTED;
    }
}
