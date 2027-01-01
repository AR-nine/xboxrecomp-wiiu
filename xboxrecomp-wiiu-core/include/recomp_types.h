#ifndef RECOMP_TYPES_H
#define RECOMP_TYPES_H
#define XR_CAFEOS_REGISTER_ABI 1
/* Generated-C ABI subset for devkitPPC GCC.
 * GCC reverse scalar storage order supplies real C lvalues for RAM only. */
#include "xr_icall.h"
#include "xr_hot.h"
#include "xr_ram_scalar.h"
#include "xr_recomp_diagnostics.h"
#include "xr_recomp_services.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifdef __cplusplus
#error "Use the C ABI with GCC C; for C++ use xr_guest_ref.hpp"
#endif
#if !defined(__GNUC__) || defined(__clang__)
#error "The Wii U C ABI requires GCC scalar_storage_order"
#endif
/* Register byte representation is x86 little endian, including cross-width
 * aliases (q[0], u[0], f[0], byte[0]). Do not take scalar field addresses. */
typedef union __attribute__((scalar_storage_order("little-endian"))) {
    float f[4];double d[2];uint32_t u[4];int32_t i[4];uint64_t q[2];
    uint8_t ub[16];int8_t b[16];uint16_t uw[8];int16_t w[8];int64_t sq[2];
} RecompXmm;
typedef union __attribute__((scalar_storage_order("little-endian"))) {
    int8_t b[8];uint8_t ub[8];int16_t w[4];uint16_t uw[4];int32_t d[2];uint32_t ud[2];uint64_t q;
} RecompMmx;
typedef struct {uint32_t address,serial;double stack[8];int top,cmp;uint16_t control,cc;} XrFpSave;
typedef struct {
    XrGuestThread *thread;XrImports *imports;XrIcallTable *calls;
    double fp_stack[8];int fp_top,df,fp_cmp;uint32_t seh_ebp;
    uint16_t fp_control_word,fp_cc;uint32_t mxcsr;
    XrFpSave fp_saves[8];unsigned fp_depth;uint32_t fp_serial;
    RecompXmm xmm[8];RecompMmx mm[8];
    unsigned diagnostic_count;char diagnostic[256];
    struct XrWorkerGroup *workers;bool worker_child,in_dpc;void *termination;uint32_t exit_status,entry_return_sp,entry_return_slot;
    void *memory_boundary;uint32_t last_guest_va;bool memory_fault;
    /* Owner-only. Fits the padding before hot_accounted on Espresso. */
    uint8_t pending_targets;
    uint32_t hot_accounted;
    /* Allocation bases stay fixed while the guest is attached. The
     * protection bytes themselves remain live across all guest threads. */
    uint8_t *scalar_ram;
    const uint8_t *scalar_rights;
} CPUContext;
/* Dedicated application thread-specific slot; attach/detach on same thread. */
bool xr_recomp_attach(CPUContext *context,XrGuestThread *thread,XrImports *imports,XrIcallTable *calls);
bool xr_recomp_detach(CPUContext *context);
CPUContext *xr_recomp_current(void);
enum {XR_REG_EAX,XR_REG_ECX,XR_REG_EDX,XR_REG_ESP,XR_REG_EBX,XR_REG_ESI,XR_REG_EDI,XR_REG_EBP,XR_REG_FS,XR_REG_EFLAGS};
uint32_t *xr_recomp_reg(unsigned reg);
void *xr_recomp_ram(uint32_t address,size_t size);
void *xr_recomp_host_span(uintptr_t pointer,size_t size);
__attribute__((noinline,cold)) uint64_t xr_recomp_load(uint32_t address,unsigned width);
__attribute__((noinline,cold)) void xr_recomp_store(uint32_t address,unsigned width,uint64_t value);
void xr_recomp_direct_target(uint32_t address);
void xr_recomp_icall_ctx(CPUContext *,uint32_t);
void xr_recomp_direct_target_ctx(CPUContext *,uint32_t);
void xr_recomp_rep_move(unsigned width);
void xr_recomp_rep_store(unsigned width);
/* Common generated accesses only. Unaligned loads, the low null page,
 * WC, other mirrors, live kernel exports and devices all take the bus.
 * The first page of the physical alias is still valid on that path.
 * A naturally aligned 1/2/4/8-byte access cannot straddle a page. */
static inline __attribute__((always_inline)) uint8_t *
xr_recomp_plain_ptr(CPUContext *c,uint32_t a,unsigned n){
    uint32_t off=a&0x7fffffffu;
    if(__builtin_expect(off-4096u>=XR_KERNEL_DATA_BASE-4096u ||
                        (a&(n-1)) || !c->scalar_rights,0))return NULL;
    if(n!=1 && n!=2 && n!=4 && n!=8)return NULL;
    /* Only default and PAGE_READWRITE are unconditionally read/write.
     * Special permissions are checked by xr_guest_load/store, including
     * read-only, executable and unmapped pages. No cached grants. */
    unsigned p=__atomic_load_n(c->scalar_rights+(off>>12),__ATOMIC_ACQUIRE);
    return __builtin_expect((p&~4u)==0,1)?c->scalar_ram+off:NULL;
}
/* Let the caller's size policy share these two accessors across a
 * translation unit. Forcing them into every guest instruction can
 * double the text footprint of a full RPX. */
static inline uint64_t
xr_recomp_fast_load_ctx(CPUContext *c,uint32_t a,unsigned n){
    const uint8_t *p=xr_recomp_plain_ptr(c,a,n);
    if(__builtin_expect(p!=NULL,1))return xr_ram_scalar_read(p,n);
    return xr_recomp_load(a,n);
}
static inline void
xr_recomp_fast_store_ctx(CPUContext *c,uint32_t a,unsigned n,uint64_t v){
    uint8_t *p=xr_recomp_plain_ptr(c,a,n);
    if(__builtin_expect(p!=NULL,1))xr_ram_scalar_write(p,n,v);
    else xr_recomp_store(a,n,v);
}
static inline uint64_t xr_recomp_fast_load(uint32_t a,unsigned n){return xr_recomp_fast_load_ctx(xr_recomp_current(),a,n);}
static inline void xr_recomp_fast_store(uint32_t a,unsigned n,uint64_t v){xr_recomp_fast_store_ctx(xr_recomp_current(),a,n,v);}
#define MEM_READ8(a) ((uint8_t)xr_recomp_fast_load((uint32_t)(a),1))
#define MEM_READ16(a) ((uint16_t)xr_recomp_fast_load((uint32_t)(a),2))
#define MEM_READ32(a) ((uint32_t)xr_recomp_fast_load((uint32_t)(a),4))
#define MEM_READ64(a) xr_recomp_fast_load((uint32_t)(a),8)
#define MEM_WRITE8(a,v) xr_recomp_fast_store((uint32_t)(a),1,(uint8_t)(v))
#define MEM_WRITE16(a,v) xr_recomp_fast_store((uint32_t)(a),2,(uint16_t)(v))
#define MEM_WRITE32(a,v) xr_recomp_fast_store((uint32_t)(a),4,(uint32_t)(v))
#define MEM_WRITE64(a,v) xr_recomp_fast_store((uint32_t)(a),8,(uint64_t)(v))
#define MEM_READS8(a) ((int8_t)MEM_READ8(a))
#define MEM_READS16(a) ((int16_t)MEM_READ16(a))
#define MEM_READS32(a) ((int32_t)MEM_READ32(a))
#define MEM_READS64(a) ((int64_t)MEM_READ64(a))
#define MEM_WRITES8 MEM_WRITE8
#define MEM_WRITES16 MEM_WRITE16
#define MEM_WRITES32 MEM_WRITE32
#define MEM_WRITES64 MEM_WRITE64
static inline float MEM_READF(uint32_t a){uint32_t u=MEM_READ32(a);float f;memcpy(&f,&u,4);return f;}
static inline double MEM_READD(uint32_t a){uint64_t u=MEM_READ64(a);double f;memcpy(&f,&u,8);return f;}
static inline void MEM_WRITEF(uint32_t a,float f){uint32_t u;memcpy(&u,&f,4);MEM_WRITE32(a,u);}
static inline void MEM_WRITED(uint32_t a,double f){uint64_t u;memcpy(&u,&f,8);MEM_WRITE64(a,u);}
#define XR_MEM_UPDATE(read,write,a,op,v) do {uint32_t _xr_addr=(uint32_t)(a);__auto_type _xr_old=read(_xr_addr);write(_xr_addr,_xr_old op (v));}while(0)

/* Byte spans only; casting a returned address to a native multibyte scalar
 * pointer does not reverse endianness. Typed helpers require full extent. */
#define XBOX_PTR(a) ((uintptr_t)xr_recomp_ram((uint32_t)(a),1))
#define XBOX_PTR_BYTES(a,n) xr_recomp_ram((uint32_t)(a),(size_t)(n))
enum {XR_AT_ADD,XR_AT_OR,XR_AT_AND,XR_AT_XOR,XR_AT_XCHG,XR_AT_CAS};
uint64_t xr_recomp_atomic(uintptr_t p,unsigned width,unsigned op,uint64_t compare,uint64_t value);
bool xr_recomp_try_icall(uint32_t target);
bool xr_recomp_pump_dpcs(void);
/* Guest EFLAGS.IF only. No host CPU interrupt masking. */
void xr_set_interrupts_enabled(int enabled);
int xr_are_interrupts_enabled(void);
bool xr_dispatch_pending_irq(void);
#define XR_ENTRY_RETURN_SENTINEL UINT32_C(0xfffffff0)
bool xr_recomp_run_entry(uint32_t target,const uint32_t *args,unsigned count,uint32_t *status);
void xr_recomp_icall(uint32_t target);
uint32_t xbox_MmioLoad(uint32_t va,int size);
void xbox_MmioStore(uint32_t va,uint32_t value,int size);
#define XR_LE_FIELD(name,type) typedef struct __attribute__((packed,may_alias,scalar_storage_order("little-endian"))) {type value;} name
XR_LE_FIELD(XrLEU8,uint8_t);XR_LE_FIELD(XrLEU16,uint16_t);XR_LE_FIELD(XrLEU32,uint32_t);XR_LE_FIELD(XrLEU64,uint64_t);
XR_LE_FIELD(XrLES8,int8_t);XR_LE_FIELD(XrLES16,int16_t);XR_LE_FIELD(XrLES32,int32_t);XR_LE_FIELD(XrLES64,int64_t);
XR_LE_FIELD(XrLEFloat,float);XR_LE_FIELD(XrLEDouble,double);
#undef XR_LE_FIELD
#define XBOX_PTR_TYPED(t,a) ((volatile t *)xr_recomp_ram((uint32_t)(a),sizeof(t)))
#define XR_MEM_FIELD(t,a) (XBOX_PTR_TYPED(t,a)->value)
#define MEM8(a) XR_MEM_FIELD(XrLEU8,a)
#define MEM16(a) XR_MEM_FIELD(XrLEU16,a)
#define MEM32(a) XR_MEM_FIELD(XrLEU32,a)
#define MEM64(a) XR_MEM_FIELD(XrLEU64,a)
#define SMEM8(a) XR_MEM_FIELD(XrLES8,a)
#define SMEM16(a) XR_MEM_FIELD(XrLES16,a)
#define SMEM32(a) XR_MEM_FIELD(XrLES32,a)
#define SMEM64(a) XR_MEM_FIELD(XrLES64,a)
#define MEMF(a) XR_MEM_FIELD(XrLEFloat,a)
#define MEMD(a) XR_MEM_FIELD(XrLEDouble,a)
#define MMIO_RD8(a) ((uint8_t)xbox_MmioLoad((uint32_t)(a),1))
#define MMIO_RD16(a) ((uint16_t)xbox_MmioLoad((uint32_t)(a),2))
#define MMIO_RD32(a) xbox_MmioLoad((uint32_t)(a),4)
#define MMIO_WR8(a,v) xbox_MmioStore((uint32_t)(a),(uint8_t)(v),1)
#define MMIO_WR16(a,v) xbox_MmioStore((uint32_t)(a),(uint16_t)(v),2)
#define MMIO_WR32(a,v) xbox_MmioStore((uint32_t)(a),(uint32_t)(v),4)
#define g_eax (*xr_recomp_reg(XR_REG_EAX))
#define g_ecx (*xr_recomp_reg(XR_REG_ECX))
#define g_edx (*xr_recomp_reg(XR_REG_EDX))
#define g_esp (*xr_recomp_reg(XR_REG_ESP))
#define g_ebx (*xr_recomp_reg(XR_REG_EBX))
#define g_esi (*xr_recomp_reg(XR_REG_ESI))
#define g_edi (*xr_recomp_reg(XR_REG_EDI))
#define g_ebp (*xr_recomp_reg(XR_REG_EBP))
#define g_fs_base (*xr_recomp_reg(XR_REG_FS))
#define XBOX_FS_BASE g_fs_base
#define g_eflags (*xr_recomp_reg(XR_REG_EFLAGS))
#define g_fp_stack (xr_recomp_current()->fp_stack)
#define g_fp_top (xr_recomp_current()->fp_top)
#define g_df (xr_recomp_current()->df)
#define g_seh_ebp (xr_recomp_current()->seh_ebp)
#define g_fp_cmp (xr_recomp_current()->fp_cmp)
#define g_fp_control_word (xr_recomp_current()->fp_control_word)
#define g_fp_cc (xr_recomp_current()->fp_cc)
#define g_mxcsr (xr_recomp_current()->mxcsr)
#define g_xmm0 (xr_recomp_current()->xmm[0])
#define g_xmm1 (xr_recomp_current()->xmm[1])
#define g_xmm2 (xr_recomp_current()->xmm[2])
#define g_xmm3 (xr_recomp_current()->xmm[3])
#define g_xmm4 (xr_recomp_current()->xmm[4])
#define g_xmm5 (xr_recomp_current()->xmm[5])
#define g_xmm6 (xr_recomp_current()->xmm[6])
#define g_xmm7 (xr_recomp_current()->xmm[7])
#define g_mm0 (xr_recomp_current()->mm[0])
#define g_mm1 (xr_recomp_current()->mm[1])
#define g_mm2 (xr_recomp_current()->mm[2])
#define g_mm3 (xr_recomp_current()->mm[3])
#define g_mm4 (xr_recomp_current()->mm[4])
#define g_mm5 (xr_recomp_current()->mm[5])
#define g_mm6 (xr_recomp_current()->mm[6])
#define g_mm7 (xr_recomp_current()->mm[7])
#define PUSH32(sp,val) do {uint32_t _xr_v=(uint32_t)(val);(sp)-=4;MEM_WRITE32(sp,_xr_v);}while(0)
#define POP32(sp,dst) do {(dst)=MEM_READ32(sp);(sp)+=4;}while(0)
#define BSWAP16(v) __builtin_bswap16((uint16_t)(v))
#define BSWAP32(v) __builtin_bswap32((uint32_t)(v))
#define RECOMP_PARITY8(v) (!__builtin_parity((uint8_t)(v)))
#define RECOMP_DF_STEP(n) (g_df?-(int32_t)(n):(int32_t)(n))
#define RECOMP_EFL_WRITABLE 0x00247fd5u
static inline uint32_t recomp_pushfd(uint32_t known,uint32_t bits){return (g_eflags&~(known|0x400u))|(bits&known)|2u|(g_df?0x400u:0u);}
static inline void recomp_popfd(uint32_t v){
    uint32_t old=g_eflags;
    g_eflags=(v&RECOMP_EFL_WRITABLE)|2u;g_df=(v>>10)&1u;
    if((old^g_eflags)&0x200u)xr_set_interrupts_enabled((g_eflags&0x200u)!=0);
}
#define RECOMP_ICALL(v) xr_recomp_icall((uint32_t)(v))
#define ICALL(v) RECOMP_ICALL(v)
/* A direct translated call already has its guest return address on the stack.
 * The callee owns RET, just as in the uninstrumented desktop ABI. */
#define RECOMP_ABI_CALL(va,fn) do {xr_recomp_direct_target((uint32_t)(va));(fn)();}while(0)
#define RECOMP_ITAIL(v) RECOMP_ICALL(v)
#define RECOMP_SPIN_WAIT(va) do {xbox_SpinWait((uint32_t)(va));}while(0)
#define RECOMP_UNIMPL(text,va) recomp_unimpl((text),(uint32_t)(va))
/* Unknown targets are fatal, never a fabricated success. */
#define RECOMP_ICALL_SAFE(v,sp) do {(void)(sp);RECOMP_ICALL(v);}while(0)
#define RECOMP_ICALL_SAFE_AT(v,sp,site) do {(void)(site);RECOMP_ICALL_SAFE(v,sp);}while(0)
#include "xr_recomp_math.h"

/* Transfer register lanes explicitly in guest order. A word-aligned vector
 * wholly inside a regular page needs one permission check. Keep the lane
 * operations for MMIO, unaligned accesses and precise cross-page faults. */
static inline uint8_t *xr_vector_span(CPUContext *ctx,uint32_t a,unsigned size,unsigned access){
    if(a<4096||(a&4095u)>4096u-size)return NULL;
    return xr_ram_scalar_ptr(ctx->thread->memory,a,4,access);
}
static inline RecompMmx xr_mmx_load_ctx(CPUContext *ctx,uint32_t a){
    const uint8_t *p=xr_vector_span(ctx,a,8,XR_ACCESS_READ);
    if(!p)return MMX_MEM(a);
    RecompMmx v;
    /* The vector object representation already has guest byte order. */
    memcpy(&v,__builtin_assume_aligned(p,4),sizeof v);
    return v;
}
static inline void xr_mmx_store_ctx(CPUContext *ctx,uint32_t a,RecompMmx v){
    uint8_t *p=xr_vector_span(ctx,a,8,XR_ACCESS_WRITE);
    if(p)memcpy(__builtin_assume_aligned(p,4),&v,sizeof v);
    else MMX_STORE(a,v);
}
static inline RecompXmm xr_xmm_load_ctx(CPUContext *ctx,uint32_t a){
    const uint8_t *p=xr_vector_span(ctx,a,16,XR_ACCESS_READ);
    if(!p)return XMM_MEM(a);
    RecompXmm v;
    memcpy(&v,__builtin_assume_aligned(p,4),sizeof v);
    return v;
}
static inline void xr_xmm_store_ctx(CPUContext *ctx,uint32_t a,RecompXmm v){
    uint8_t *p=xr_vector_span(ctx,a,16,XR_ACCESS_WRITE);
    if(p)memcpy(__builtin_assume_aligned(p,4),&v,sizeof v);
    else XMM_STORE(a,v);
}
#include "xr_recomp_intrinsics.h"
#include "xr_recomp_atomic.h"
/* Resolve members before the generated short register aliases are defined. */
static inline uint32_t *xr_recomp_reg_ctx(CPUContext *ctx,unsigned reg){
    XrGuestThread *t=ctx->thread;
    switch(reg){case XR_REG_EAX:return &t->frame.eax;case XR_REG_ECX:return &t->ecx;case XR_REG_EDX:return &t->frame.edx;
    case XR_REG_ESP:return &t->frame.esp;case XR_REG_EBX:return &t->ebx;case XR_REG_ESI:return &t->esi;
    case XR_REG_EDI:return &t->edi;case XR_REG_EBP:return &t->ebp;case XR_REG_FS:return &t->fs;case XR_REG_EFLAGS:return &t->eflags;default:abort();}
}
#if defined(RECOMP_GENERATED_CODE) && defined(XR_RECOMP_CACHED_CONTEXT)
/* Every opted-in function declares a thread-local context pointer at entry.
 * The context object remains stable through nested calls and callbacks, even
 * when registers are saved/restored or the CafeOS worker migrates. */
#if XR_PROFILE_TOP10
#define XR_RECOMP_CONTEXT() CPUContext *const _xr_cpu __attribute__((unused))=(xr_recomp_current)(); \
    static XrHotSite _xr_site={.name=__func__}; \
    XrHotCall _xr_call __attribute__((cleanup(xr_hot_leave)))=xr_hot_begin(&_xr_site,&_xr_cpu->hot_accounted)
#else
#define XR_RECOMP_CONTEXT() CPUContext *const _xr_cpu __attribute__((unused))=(xr_recomp_current)()
#endif
#define xr_recomp_current() (_xr_cpu)
/* The non-generated ABI still resolves TLS. Inside a translated function
 * the same attached context is already live, including for FP transfers. */
#undef RECOMP_ABI_CALL
#define RECOMP_ABI_CALL(va,fn) do {xr_recomp_direct_target_ctx(_xr_cpu,(uint32_t)(va));(fn)();}while(0)
#undef RECOMP_ICALL
#define RECOMP_ICALL(v) xr_recomp_icall_ctx(_xr_cpu,(uint32_t)(v))
static inline float xr_cached_readf(CPUContext *c,uint32_t a){
    uint32_t u=(uint32_t)xr_recomp_fast_load_ctx(c,a,4);float f;memcpy(&f,&u,4);return f;
}
static inline double xr_cached_readd(CPUContext *c,uint32_t a){
    uint64_t u=xr_recomp_fast_load_ctx(c,a,8);double f;memcpy(&f,&u,8);return f;
}
static inline void xr_cached_writef(CPUContext *c,uint32_t a,float f){
    uint32_t u;memcpy(&u,&f,4);xr_recomp_fast_store_ctx(c,a,4,u);
}
static inline void xr_cached_writed(CPUContext *c,uint32_t a,double f){
    uint64_t u;memcpy(&u,&f,8);xr_recomp_fast_store_ctx(c,a,8,u);
}
#define MEM_READF(a) xr_cached_readf(_xr_cpu,(a))
#define MEM_READD(a) xr_cached_readd(_xr_cpu,(a))
#define MEM_WRITEF(a,v) xr_cached_writef(_xr_cpu,(a),(v))
#define MEM_WRITED(a,v) xr_cached_writed(_xr_cpu,(a),(v))
#define xr_recomp_fast_load(a,n) xr_recomp_fast_load_ctx(_xr_cpu,(a),(n))
#define xr_recomp_fast_store(a,n,v) xr_recomp_fast_store_ctx(_xr_cpu,(a),(n),(v))
#define MMX_MEM(a) xr_mmx_load_ctx(_xr_cpu,(a))
#define MMX_STORE(a,v) xr_mmx_store_ctx(_xr_cpu,(a),(v))
#define XMM_MEM(a) xr_xmm_load_ctx(_xr_cpu,(a))
#define XMM_STORE(a,v) xr_xmm_store_ctx(_xr_cpu,(a),(v))
#undef g_eax
#define g_eax (*xr_recomp_reg_ctx(_xr_cpu,XR_REG_EAX))
#undef g_ecx
#define g_ecx (*xr_recomp_reg_ctx(_xr_cpu,XR_REG_ECX))
#undef g_edx
#define g_edx (*xr_recomp_reg_ctx(_xr_cpu,XR_REG_EDX))
#undef g_esp
#define g_esp (*xr_recomp_reg_ctx(_xr_cpu,XR_REG_ESP))
#undef g_ebx
#define g_ebx (*xr_recomp_reg_ctx(_xr_cpu,XR_REG_EBX))
#undef g_esi
#define g_esi (*xr_recomp_reg_ctx(_xr_cpu,XR_REG_ESI))
#undef g_edi
#define g_edi (*xr_recomp_reg_ctx(_xr_cpu,XR_REG_EDI))
#undef g_ebp
#define g_ebp (*xr_recomp_reg_ctx(_xr_cpu,XR_REG_EBP))
#undef g_fs_base
#define g_fs_base (*xr_recomp_reg_ctx(_xr_cpu,XR_REG_FS))
#undef g_eflags
#define g_eflags (*xr_recomp_reg_ctx(_xr_cpu,XR_REG_EFLAGS))
#endif
#ifdef RECOMP_GENERATED_CODE
#define eax g_eax
#define ecx g_ecx
#define edx g_edx
#define esp g_esp
#define ebx g_ebx
#define esi g_esi
#define edi g_edi
#define xmm0 g_xmm0
#define xmm1 g_xmm1
#define xmm2 g_xmm2
#define xmm3 g_xmm3
#define xmm4 g_xmm4
#define xmm5 g_xmm5
#define xmm6 g_xmm6
#define xmm7 g_xmm7
#define mm0 g_mm0
#define mm1 g_mm1
#define mm2 g_mm2
#define mm3 g_mm3
#define mm4 g_mm4
#define mm5 g_mm5
#define mm6 g_mm6
#define mm7 g_mm7
#endif
#endif
