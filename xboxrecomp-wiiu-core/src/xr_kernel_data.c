#include "xr_kernel_data.h"
#include "xr_nt.h"
#include <string.h>
#include <errno.h>

typedef enum {DEFAULT,EXTERNAL,UNAVAILABLE} Mode;
typedef struct {unsigned ordinal;uint32_t offset,size;Mode mode;} Data;
static const Data entries[]={
#define XR_DATA_EXPORT(o,n,off,size,mode) {o,off,size,mode},
#include "xr_data_exports.inc"
#undef XR_DATA_EXPORT
};
_Static_assert(sizeof entries/sizeof *entries<=32,"kernel data availability mask");
#define TICK_OFFSET 0x050u
#define MODEL_BUFFER 0x700u
#define SERIAL_BUFFER 0x740u
#define IMAGE_BUFFER 0x780u
#define IMAGE_CAP 512u
static void put16(uint8_t *p,uint16_t v){p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8);}
static void put32(uint8_t *p,uint32_t v){for(unsigned i=0;i<4;i++)p[i]=(uint8_t)(v>>(i*8));}
static uint8_t *region(XrMemory *m){return m->ram+XR_KERNEL_DATA_BASE;}
static int index_for(unsigned ordinal){for(unsigned i=0;i<sizeof entries/sizeof *entries;i++)if(entries[i].ordinal==ordinal)return (int)i;return -1;}
static bool string_data(XrMemory *m,uint32_t desc,uint32_t buffer,uint32_t cap,const char *text){
    size_t n=strlen(text);if(n>=cap)return false;
    uint8_t *p=region(m);memset(p+buffer,0,cap);memcpy(p+buffer,text,n);
    put16(p+desc,(uint16_t)n);put16(p+desc+2,(uint16_t)(n+1));put32(p+desc+4,XR_KERNEL_DATA_BASE+buffer);return true;
}
bool xr_kernel_data_set_image_path(XrMemory *m,const char *path){
    return m&&m->ram&&path&&*path&&string_data(m,0x0d0,IMAGE_BUFFER,IMAGE_CAP,path);
}
void xr_kernel_data_init(XrMemory *m){
    if(!m||!m->ram)return;
    uint8_t *p=region(m);memset(p,0,XR_KERNEL_DATA_BYTES);
    m->kernel_data_mask=0;m->kernel_start_ns=xr_monotonic_ns();
    for(unsigned i=0;i<sizeof entries/sizeof *entries;i++)if(entries[i].mode==DEFAULT)m->kernel_data_mask|=UINT32_C(1)<<i;
    /* Virtual profile: three logical cache partitions (shared VFS backing); one millisecond
     * clock; no incoming launch payload; synthetic, documented retail
     * compatibility metadata, not information from real console hardware. */
    /* Opaque type descriptors for the supported event/file object classes.
     * The data export is a pointer cell, not the type ID itself. */
    put32(p+0x000,XR_KERNEL_DATA_BASE+0x980);put32(p+0x980,0x45564e54);
    put32(p+0x040,XR_KERNEL_DATA_BASE+0x990);put32(p+0x990,0x46494c45);
    put32(p+0x070,XR_KERNEL_DATA_BASE+0x9a0);put32(p+0x9a0,0x54485244);
    put32(p+0x010,3); /* HalDiskCachePartitionCount: X/Y/Z */
    string_data(m,0x020,MODEL_BUFFER,64,"XR VIRTUAL DISK");
    string_data(m,0x030,SERIAL_BUFFER,64,"XR0000000000");
    xr_kernel_data_update_clock(m);
    put32(p+0x054,10000);
    put32(p+0x060,0);
    put32(p+0x090,0);p[0x094]=0xa1;p[0x095]=0xb1;
    put16(p+0x0b0,1);put16(p+0x0b2,0);put16(p+0x0b4,5849);put16(p+0x0b6,0);
    xr_kernel_data_set_image_path(m,"\\Device\\CdRom0\\default.xbe");
    put32(p+0x340,0);
    /* Synchronous host VFS never queues guest ATA IRPs. The embedded
       DeviceQueue list is empty and circular, as in the upstream bridge. */
    put32(p+0x428,XR_KERNEL_DATA_BASE+0x428);put32(p+0x42c,XR_KERNEL_DATA_BASE+0x428);
}
uint32_t xr_kernel_data_address(const XrMemory *m,unsigned ordinal){
    if(!m||!m->ram)return 0;
    int i=index_for(ordinal);return i>=0&&(m->kernel_data_mask&(UINT32_C(1)<<(unsigned)i))?XR_KERNEL_DATA_BASE+entries[i].offset:0;
}
bool xr_kernel_data_supply(XrMemory *m,unsigned ordinal,const void *bytes,size_t n){
    if(!m||!m->ram||!bytes)return false;
    int i=index_for(ordinal);
    if(i<0||entries[i].mode!=EXTERNAL||n!=entries[i].size)return false;
    const uint8_t *key=bytes;uint8_t nonzero=0;for(size_t j=0;j<n;j++)nonzero|=key[j];if(!nonzero)return false;
    memcpy(region(m)+entries[i].offset,bytes,n);m->kernel_data_mask|=UINT32_C(1)<<(unsigned)i;return true;
}
static uint32_t *tick_word(XrMemory *m){return (uint32_t *)(void *)(region(m)+TICK_OFFSET);}
uint32_t xr_kernel_data_update_clock(XrMemory *m){
    if(!m||!m->ram)return 0;
    uint32_t *word=tick_word(m);
    /* OSGetSystemTime (via xr_monotonic_ns), like GetTickCount, is a
     * monotonic uptime source rather than the adjustable calendar clock.
     * Convert before truncating to ULONG; skip zero on startup and wrap. */
    uint32_t prior=__atomic_load_n(word,__ATOMIC_RELAXED);
    for(;;){
        uint32_t ms=(uint32_t)(xr_monotonic_ns()/UINT64_C(1000000));
        if(!ms)ms=1;
        uint32_t encoded=__builtin_bswap32(ms);
        if(prior==encoded||__atomic_compare_exchange_n(word,&prior,encoded,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED))return ms;
        /* Another core published after our sample. Re-sample instead of
         * overwriting their newer tick with a stale one. */
    }
}
static bool overlaps_tick(uint32_t off,size_t n){
    const uint32_t tick=XR_KERNEL_DATA_BASE+TICK_OFFSET;
    return n&&off<=tick+3&&(uint64_t)off+n>tick;
}
void xr_kernel_data_refresh(XrMemory *m,uint32_t off,size_t n){
    if(overlaps_tick(off,n))xr_kernel_data_update_clock(m);
}
void xr_kernel_data_copy_read(XrMemory *m,uint32_t off,void *dst,size_t n){
    if(!overlaps_tick(off,n)){memcpy(dst,m->ram+off,n);return;}
    /* A plain memcpy of the volatile word can tear across a CPU1 update.
     * Split out the overlapping bytes from one aligned atomic snapshot. */
    const uint32_t tick=XR_KERNEL_DATA_BASE+TICK_OFFSET;
    uint8_t *out=dst;
    if(off<tick){size_t prefix=tick-off;memcpy(out,m->ram+off,prefix);out+=prefix;off+=prefix;n-=prefix;}
    uint32_t snapshot=__builtin_bswap32(xr_kernel_data_update_clock(m));
    size_t part=tick+4-off;if(part>n)part=n;
    memcpy(out,(const uint8_t *)&snapshot+(off-tick),part);
    if(n>part)memcpy(out+part,m->ram+off+part,n-part);
}
uint32_t xr_kernel_data_type(const XrMemory *m,unsigned ordinal){
    if(!xr_kernel_data_address(m,ordinal))return 0;
    if(ordinal==16)return XR_KERNEL_DATA_BASE+0x980;
    if(ordinal==71)return XR_KERNEL_DATA_BASE+0x990;
    if(ordinal==259)return XR_KERNEL_DATA_BASE+0x9a0;
    return 0;
}
static unsigned read16(const uint8_t *p){return (unsigned)p[0]|(unsigned)p[1]<<8;}
static void secret_wipe(void *p,size_t n){volatile uint8_t *b=p;while(n--)*b++=0;}
XrKeysStatus xr_kernel_data_load_keys(XrMemory *m,FILE *f){
    if(!m||!m->ram||!f)return XR_KEYS_INVALID;
    /* The six possible external records total 604 bytes, plus headers. */
    uint8_t buf[8+6*4+604+1]={0};size_t n=fread(buf,1,sizeof buf,f);XrKeysStatus st=XR_KEYS_INVALID;
    if(ferror(f)){st=XR_KEYS_IO;goto done;}
    if(n<8||n==sizeof buf||memcmp(buf,"XRK1",4)||buf[5]||buf[6]||buf[7]||!buf[4]||buf[4]>6)goto done;
    uint32_t seen=0;size_t pos=8;
    for(unsigned j=0;j<buf[4];j++){
        if(n-pos<4)goto done;
        unsigned ord=read16(buf+pos),len=read16(buf+pos+2);pos+=4;int i=index_for(ord);
        if(i<0||entries[i].mode!=EXTERNAL||len!=entries[i].size||len>n-pos||(seen&(UINT32_C(1)<<(unsigned)i)))goto done;
        uint8_t nonzero=0;for(unsigned k=0;k<len;k++)nonzero|=buf[pos+k];if(!nonzero)goto done;
        seen|=UINT32_C(1)<<(unsigned)i;pos+=len;
    }
    if(pos!=n)goto done;
    /* Only now publish any data. Caller must be quiescent. */
    pos=8;for(unsigned j=0;j<buf[4];j++){
        unsigned ord=read16(buf+pos),len=read16(buf+pos+2);pos+=4;
        xr_kernel_data_supply(m,ord,buf+pos,len);pos+=len;
    }
    st=XR_KEYS_OK;
done:secret_wipe(buf,sizeof buf);return st;
}
XrKeysStatus xr_kernel_data_load_keys_file(XrMemory *m,const char *path){
    if(!m||!m->ram||!path||!*path)return XR_KEYS_INVALID;
    FILE *f=fopen(path,"rb");if(!f)return errno==ENOENT?XR_KEYS_ABSENT:XR_KEYS_IO;
    XrKeysStatus st=xr_kernel_data_load_keys(m,f);fclose(f);return st;
}
XrKeysStatus xr_kernel_data_load_keys_vfs(XrMemory *m,XrNt *nt,const char *guest_path){
    char path[1024];if(xr_nt_path(nt,guest_path,path,sizeof path,false)!=XR_NT_OK)return XR_KEYS_INVALID;
    return xr_kernel_data_load_keys_file(m,path);
}
