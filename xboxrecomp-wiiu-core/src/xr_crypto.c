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
/* Bounded LE limb arithmetic; no key material or canned signature result.
 * The exponent may be any n-limb integer. Modular addition uses carry and
 * subtraction to maintain a reduced result, including full-width moduli. */
#define BN_MAX 64u
static int bn_cmp(const uint32_t *a,const uint32_t *b,unsigned n){
    while(n--){if(a[n]!=b[n])return a[n]<b[n]?-1:1;}return 0;
}
static void bn_sub(uint32_t *a,const uint32_t *b,unsigned n){
    uint64_t borrow=0;for(unsigned i=0;i<n;i++){uint64_t v=(uint64_t)b[i]+borrow;uint32_t old=a[i];a[i]=(uint32_t)((uint64_t)old-v);borrow=old<v;}
}
static void bn_addmod(uint32_t *a,const uint32_t *b,const uint32_t *mod,unsigned n){
    uint64_t carry=0;for(unsigned i=0;i<n;i++){uint64_t v=(uint64_t)a[i]+b[i]+carry;a[i]=(uint32_t)v;carry=v>>32;}
    if(carry||bn_cmp(a,mod,n)>=0)bn_sub(a,mod,n);
}
static void bn_reduce(uint32_t *out,const uint32_t *in,const uint32_t *mod,unsigned n){
    uint32_t one[BN_MAX]={1};memset(out,0,n*4);
    if(bn_cmp(one,mod,n)>=0)return;
    for(unsigned i=n*32;i;i--){bn_addmod(out,out,mod,n);if((in[(i-1)/32]>>((i-1)%32))&1)bn_addmod(out,one,mod,n);}
}
static void bn_mulmod(uint32_t *out,const uint32_t *a,const uint32_t *b,const uint32_t *mod,unsigned n){
    uint32_t result[BN_MAX]={0};unsigned bits=n*32;
    while(bits&&!((b[(bits-1)/32]>>((bits-1)%32))&1))--bits;
    while(bits){--bits;bn_addmod(result,result,mod,n);if((b[bits/32]>>(bits%32))&1)bn_addmod(result,a,mod,n);}
    memcpy(out,result,n*4);wipe(result,sizeof result);
}
static void bn_pow(uint32_t *r,const uint32_t *b,const uint32_t *e,const uint32_t *d,unsigned n){
    uint32_t reduced[BN_MAX]={0};memset(r,0,n*4);r[0]=1;
    if(bn_cmp(r,d,n)>=0)memset(r,0,n*4);
    bn_reduce(reduced,b,d,n);
    unsigned bits=n*32;while(bits&&!((e[(bits-1)/32]>>((bits-1)%32))&1))--bits;
    while(bits){--bits;bn_mulmod(r,r,r,d,n);if((e[bits/32]>>(bits%32))&1)bn_mulmod(r,r,reduced,d,n);}
    wipe(reduced,sizeof reduced);
}
static uint32_t modexp(XrMemory *m,const uint32_t *a){
    unsigned n=a[4];if(!n||n>BN_MAX)return 0;
    uint8_t *output=span(m,a[0],n*4),*base=span(m,a[1],n*4),*exp=span(m,a[2],n*4),*mod=span(m,a[3],n*4);
    if(!output||!base||!exp||!mod)return 0;
    uint32_t b[BN_MAX]={0},e[BN_MAX]={0},d[BN_MAX]={0},r[BN_MAX]={0};
    bool nonzero=false;
    for(unsigned i=0;i<n;i++){b[i]=getle(base+4*i);e[i]=getle(exp+4*i);d[i]=getle(mod+4*i);nonzero|=d[i]!=0;}
    if(!nonzero)return 0;
    bn_pow(r,b,e,d,n);
    for(unsigned i=0;i<n;i++)putle(output+4*i,r[i]);
    wipe(b,sizeof b);wipe(e,sizeof e);wipe(d,sizeof d);wipe(r,sizeof r);return 1;
}

/* Strict standard EMSA-PKCS1-v1_5/SHA-1 for the 2048-bit RSA1 public blob
 * (20 byte LE header, 256 byte LE modulus, 8 reserved bytes). Signature
 * integer is LE like the other Xbox bignum buffers. No fallback acceptance. */
static uint32_t verify_pkcs1(XrMemory *m,const uint32_t *a){
    const uint8_t *hash=span(m,a[0],20),*key=span(m,a[1],284),*sig=span(m,a[2],256);
    if(!hash||!key||!sig||getle(key)!=0x31415352u||getle(key+4)!=264||getle(key+8)!=2048||getle(key+12)!=255)return 0;
    uint32_t exp=getle(key+16);if(exp<3||!(exp&1))return 0;
    uint32_t b[BN_MAX],d[BN_MAX],e[BN_MAX]={0},r[BN_MAX];e[0]=exp;
    for(unsigned i=0;i<BN_MAX;i++){b[i]=getle(sig+4*i);d[i]=getle(key+20+4*i);}
    if(!(d[0]&1)||!(d[BN_MAX-1]&0x80000000u)||bn_cmp(b,d,BN_MAX)>=0)return 0;
    bn_pow(r,b,e,d,BN_MAX);
    uint8_t em[256],expected[256];
    for(unsigned i=0;i<256;i++)em[255-i]=(uint8_t)(r[i/4]>>(8*(i%4)));
    static const uint8_t prefix[]={0x30,0x21,0x30,0x09,0x06,0x05,0x2b,0x0e,0x03,0x02,0x1a,0x05,0x00,0x04,0x14};
    expected[0]=0;expected[1]=1;memset(expected+2,0xff,sizeof expected-3-sizeof prefix-20);
    unsigned off=sizeof expected-sizeof prefix-20;expected[off-1]=0;memcpy(expected+off,prefix,sizeof prefix);memcpy(expected+off+sizeof prefix,hash,20);
    uint8_t difference=0;for(unsigned i=0;i<256;i++)difference|=em[i]^expected[i];
    wipe(r,sizeof r);wipe(em,sizeof em);return difference==0;
}
/* FIPS DES permutations. The portable paired key-table representation is
 * sixteen 48-bit round keys padded to 8 LE bytes, repeated for EDE3. */
static const uint8_t ip[]={58,50,42,34,26,18,10,2,60,52,44,36,28,20,12,4,62,54,46,38,30,22,14,6,64,56,48,40,32,24,16,8,57,49,41,33,25,17,9,1,59,51,43,35,27,19,11,3,61,53,45,37,29,21,13,5,63,55,47,39,31,23,15,7};
static const uint8_t fp[]={40,8,48,16,56,24,64,32,39,7,47,15,55,23,63,31,38,6,46,14,54,22,62,30,37,5,45,13,53,21,61,29,36,4,44,12,52,20,60,28,35,3,43,11,51,19,59,27,34,2,42,10,50,18,58,26,33,1,41,9,49,17,57,25};
static const uint8_t pc1[]={57,49,41,33,25,17,9,1,58,50,42,34,26,18,10,2,59,51,43,35,27,19,11,3,60,52,44,36,63,55,47,39,31,23,15,7,62,54,46,38,30,22,14,6,61,53,45,37,29,21,13,5,28,20,12,4};
static const uint8_t pc2[]={14,17,11,24,1,5,3,28,15,6,21,10,23,19,12,4,26,8,16,7,27,20,13,2,41,52,31,37,47,55,30,40,51,45,33,48,44,49,39,56,34,53,46,42,50,36,29,32};
static const uint8_t expand[]={32,1,2,3,4,5,4,5,6,7,8,9,8,9,10,11,12,13,12,13,14,15,16,17,16,17,18,19,20,21,20,21,22,23,24,25,24,25,26,27,28,29,28,29,30,31,32,1};
static const uint8_t perm[]={16,7,20,21,29,12,28,17,1,15,23,26,5,18,31,10,2,8,24,14,32,27,3,9,19,13,30,6,22,11,4,25};
static const uint8_t sb[8][64]={
{14,4,13,1,2,15,11,8,3,10,6,12,5,9,0,7,0,15,7,4,14,2,13,1,10,6,12,11,9,5,3,8,4,1,14,8,13,6,2,11,15,12,9,7,3,10,5,0,15,12,8,2,4,9,1,7,5,11,3,14,10,0,6,13},
{15,1,8,14,6,11,3,4,9,7,2,13,12,0,5,10,3,13,4,7,15,2,8,14,12,0,1,10,6,9,11,5,0,14,7,11,10,4,13,1,5,8,12,6,9,3,2,15,13,8,10,1,3,15,4,2,11,6,7,12,0,5,14,9},
{10,0,9,14,6,3,15,5,1,13,12,7,11,4,2,8,13,7,0,9,3,4,6,10,2,8,5,14,12,11,15,1,13,6,4,9,8,15,3,0,11,1,2,12,5,10,14,7,1,10,13,0,6,9,8,7,4,15,14,3,11,5,2,12},
{7,13,14,3,0,6,9,10,1,2,8,5,11,12,4,15,13,8,11,5,6,15,0,3,4,7,2,12,1,10,14,9,10,6,9,0,12,11,7,13,15,1,3,14,5,2,8,4,3,15,0,6,10,1,13,8,9,4,5,11,12,7,2,14},
{2,12,4,1,7,10,11,6,8,5,3,15,13,0,14,9,14,11,2,12,4,7,13,1,5,0,15,10,3,9,8,6,4,2,1,11,10,13,7,8,15,9,12,5,6,3,0,14,11,8,12,7,1,14,2,13,6,15,0,9,10,4,5,3},
{12,1,10,15,9,2,6,8,0,13,3,4,14,7,5,11,10,15,4,2,7,12,9,5,6,1,13,14,0,11,3,8,9,14,15,5,2,8,12,3,7,0,4,10,1,13,11,6,4,3,2,12,9,5,15,10,11,14,1,7,6,0,8,13},
{4,11,2,14,15,0,8,13,3,12,9,7,5,10,6,1,13,0,11,7,4,9,1,10,14,3,5,12,2,15,8,6,1,4,11,13,12,3,7,14,10,15,6,8,0,5,9,2,6,11,13,8,1,4,10,7,9,5,0,15,14,2,3,12},
{13,2,8,4,6,15,11,1,10,9,3,14,5,0,12,7,1,15,13,8,10,3,7,4,12,5,6,11,0,14,9,2,7,11,4,1,9,12,14,2,0,6,10,13,15,3,5,8,2,1,14,7,4,10,8,13,15,12,9,0,3,5,6,11}};
static uint64_t permutation(uint64_t v,unsigned width,const uint8_t *table,unsigned n){
    uint64_t out=0;for(unsigned i=0;i<n;i++)out=(out<<1)|((v>>(width-table[i]))&1);return out;
}
static uint64_t be64(const uint8_t *p){uint64_t v=0;for(unsigned i=0;i<8;i++)v=(v<<8)|p[i];return v;}
static void storebe64(uint8_t *p,uint64_t v){for(unsigned i=0;i<8;i++)p[i]=(uint8_t)(v>>(56-8*i));}
static void des_keys(uint64_t keys[16],const uint8_t *raw){
    uint64_t k=permutation(be64(raw),64,pc1,56);uint32_t c=(uint32_t)(k>>28),d=(uint32_t)k&0xfffffffu;
    for(unsigned i=0;i<16;i++){unsigned shift=(i==0||i==1||i==8||i==15)?1:2;c=((c<<shift)|(c>>(28-shift)))&0xfffffffu;d=((d<<shift)|(d>>(28-shift)))&0xfffffffu;keys[i]=permutation(((uint64_t)c<<28)|d,56,pc2,48);}
}
static uint64_t des(uint64_t x,const uint64_t keys[16],bool enc){
    x=permutation(x,64,ip,64);uint32_t l=(uint32_t)(x>>32),r=(uint32_t)x;
    for(unsigned i=0;i<16;i++){
        uint64_t mix=permutation(r,32,expand,48)^keys[enc?i:15-i];uint32_t f=0;
        for(unsigned j=0;j<8;j++){unsigned z=(unsigned)(mix>>(42-6*j))&63u;unsigned row=((z&32u)>>4)|(z&1u);f=(f<<4)|sb[j][row*16+((z>>1)&15)];}
        uint32_t next=l^(uint32_t)permutation(f,32,perm,32);l=r;r=next;
    }
    return permutation(((uint64_t)r<<32)|l,64,fp,64);
}
static uint32_t keytable(XrMemory *m,const uint32_t *a){
    if(a[0]>1)return XR_NT_INVALID_PARAMETER;
    unsigned n=a[0]?3:1;uint8_t *out=span(m,a[1],n*128),*key=span(m,a[2],n*8);
    if(!out||!key)return XR_NT_INVALID_PARAMETER;
    uint64_t keys[3][16];for(unsigned i=0;i<n;i++)des_keys(keys[i],key+i*8);
    for(unsigned i=0;i<n*16;i++){uint64_t v=keys[i/16][i%16];putle(out+8*i,(uint32_t)v);putle(out+8*i+4,(uint32_t)(v>>32));}
    wipe(keys,sizeof keys);return XR_NT_OK;
}
static uint32_t cbc(XrMemory *m,const uint32_t *a){
    if(a[0]>1||a[5]>1||(a[1]&7)||a[1]>1024u*1024u)return XR_NT_INVALID_PARAMETER;
    unsigned n=a[0]?3:1;uint8_t *out=span(m,a[2],a[1]),*in=span(m,a[3],a[1]),*table=span(m,a[4],n*128),*iv=span(m,a[6],8);
    if(!out||!in||!table||!iv)return XR_NT_INVALID_PARAMETER;
    if(out!=in&&out<in+a[1]&&in<out+a[1])return XR_NT_INVALID_PARAMETER;
    if(out<iv+8&&iv<out+a[1])return XR_NT_INVALID_PARAMETER;
    uint64_t keys[3][16];for(unsigned i=0;i<n*16;i++)keys[i/16][i%16]=(uint64_t)getle(table+8*i)|((uint64_t)getle(table+8*i+4)<<32);
    uint64_t chain=be64(iv);bool enc=a[5]!=0;
    for(unsigned i=0;i<a[1];i+=8){
        uint64_t block=be64(in+i),v=enc?block^chain:block;
        if(n==1)v=des(v,keys[0],enc);
        else if(enc){v=des(v,keys[0],true);v=des(v,keys[1],false);v=des(v,keys[2],true);}
        else{v=des(v,keys[2],false);v=des(v,keys[1],true);v=des(v,keys[0],false);}
        if(enc)chain=v;else{v^=chain;chain=block;}storebe64(out+i,v);
    }
    storebe64(iv,chain);wipe(keys,sizeof keys);return XR_NT_OK;
}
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
    case 344:return verify_pkcs1(m,a);
    case 345:return modexp(m,a);
    case 347:return keytable(m,a);
    case 349:return cbc(m,a);
    case 346: /* odd parity in the low bit of each DES key byte */
        if(!readable(m,a[0],a[1]))return XR_NT_INVALID_PARAMETER;
        p=span(m,a[0],a[1]);for(uint32_t i=0;i<a[1];i++){uint8_t v=p[i]&0xfeu;unsigned parity=1;for(unsigned j=1;j<8;j++)parity^=(v>>j)&1u;p[i]=v|(uint8_t)parity;}
        return XR_NT_OK;
    default:return XR_NT_NOT_SUPPORTED;
    }
}
