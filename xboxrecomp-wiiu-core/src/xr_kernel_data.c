#include "xr_kernel_data.h"
#include <string.h>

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
    /* Virtual profile: no physical cache partition model; one millisecond
     * clock; no incoming launch payload; synthetic, documented retail
     * compatibility metadata, not information from real console hardware. */
    put32(p+0x010,0);
    string_data(m,0x020,MODEL_BUFFER,64,"XR VIRTUAL DISK");
    string_data(m,0x030,SERIAL_BUFFER,64,"XR0000000000");
    put32(p+0x054,10000);
    put32(p+0x060,0);
    put32(p+0x090,0);p[0x094]=0xa1;p[0x095]=0xb1;
    put16(p+0x0b0,1);put16(p+0x0b2,0);put16(p+0x0b4,5849);put16(p+0x0b6,0);
    xr_kernel_data_set_image_path(m,"\\Device\\CdRom0\\default.xbe");
    put32(p+0x340,0);
}
uint32_t xr_kernel_data_address(const XrMemory *m,unsigned ordinal){
    if(!m||!m->ram)return 0;
    int i=index_for(ordinal);return i>=0&&(m->kernel_data_mask&(UINT32_C(1)<<(unsigned)i))?XR_KERNEL_DATA_BASE+entries[i].offset:0;
}
bool xr_kernel_data_supply(XrMemory *m,unsigned ordinal,const void *bytes,size_t n){
    if(!m||!m->ram||!bytes)return false;
    int i=index_for(ordinal);
    if(i<0||entries[i].mode!=EXTERNAL||n!=entries[i].size)return false;
    memcpy(region(m)+entries[i].offset,bytes,n);m->kernel_data_mask|=UINT32_C(1)<<(unsigned)i;return true;
}
void xr_kernel_data_refresh(XrMemory *m,uint32_t off,size_t n){
    uint32_t tick=XR_KERNEL_DATA_BASE+TICK_OFFSET;
    if(!m||!m->ram||!n||off>tick+3||(uint64_t)off+n<=tick)return;
    uint32_t ms=(uint32_t)((xr_monotonic_ns()-m->kernel_start_ns)/1000000u);
    /* Aligned single-word store preserves LE layout on big-endian Wii U. */
    __atomic_store_n((uint32_t *)(void *)(m->ram+tick),__builtin_bswap32(ms),__ATOMIC_RELAXED);
}
