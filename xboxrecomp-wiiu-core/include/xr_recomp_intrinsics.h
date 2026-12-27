#ifndef XR_RECOMP_INTRINSICS_H
#define XR_RECOMP_INTRINSICS_H
/* Portable subset. Pointer forms below expect guest little-endian byte spans,
 * not native PPC float arrays. Use XMM_MEM/STORE when passing a guest VA. */
typedef RecompXmm __m128;
typedef RecompXmm __m128i;
typedef RecompXmm __m128d;
#define _MM_SHUFFLE(z,y,x,w) (((z)<<6)|((y)<<4)|((x)<<2)|(w))
static inline __m128 _mm_setzero_ps(void){return XMM_ZERO();}
static inline __m128i _mm_setzero_si128(void){return XMM_ZERO();}
static inline __m128 _mm_set_ps(float a3,float a2,float a1,float a0){__m128 r;r.f[0]=a0;r.f[1]=a1;r.f[2]=a2;r.f[3]=a3;return r;}
static inline __m128 _mm_set1_ps(float v){return _mm_set_ps(v,v,v,v);}
static inline __m128 _mm_set_ss(float v){return XMM_SCALAR(v);}
static inline __m128i _mm_set_epi32(int a3,int a2,int a1,int a0){__m128i r;r.i[0]=a0;r.i[1]=a1;r.i[2]=a2;r.i[3]=a3;return r;}
static inline __m128i _mm_set1_epi32(int v){return _mm_set_epi32(v,v,v,v);}
static inline __m128 _mm_loadu_ps(const void *p){const uint8_t *b=xr_recomp_host_span((uintptr_t)p,16);__m128 r;for(unsigned j=0;j<16;j++)r.ub[j]=b[j];return r;}
static inline void _mm_storeu_ps(void *p,__m128 v){uint8_t *b=xr_recomp_host_span((uintptr_t)p,16);for(unsigned j=0;j<16;j++)b[j]=v.ub[j];}
#define _mm_loadu_si128(p) _mm_loadu_ps(p)
#define _mm_storeu_si128(p,v) _mm_storeu_ps(p,v)
#define _mm_loadu_pd(p) _mm_loadu_ps(p)
#define _mm_storeu_pd(p,v) _mm_storeu_ps(p,v)
#define _mm_add_ps XMM_ADD
#define _mm_sub_ps XMM_SUB
#define _mm_mul_ps XMM_MUL
#define _mm_div_ps XMM_DIV
#define _mm_min_ps XMM_MIN
#define _mm_max_ps XMM_MAX
#define _mm_and_ps XMM_AND
#define _mm_or_ps XMM_OR
#define _mm_xor_ps XMM_XOR
#define _mm_andnot_ps XMM_ANDN
#define _mm_shuffle_ps XMM_SHUFFLE
#define _mm_unpacklo_ps XMM_UNPACK_LOW
#define _mm_unpackhi_ps XMM_UNPACK_HIGH
#define _mm_movemask_ps XMM_MOVEMASK
#define _mm_cmpeq_ps XMM_CMP_EQ
#define _mm_cmplt_ps XMM_CMP_LT
#define _mm_cmple_ps XMM_CMP_LE
#define _mm_cmpneq_ps XMM_CMP_NEQ
static inline __m128 _mm_sqrt_ps(__m128 a){return XMM_SQRT(a,a);}
static inline __m128 _mm_rcp_ps(__m128 a){return XMM_RCP(a,a);}
static inline __m128 _mm_rsqrt_ps(__m128 a){return XMM_RSQRT(a,a);}
static inline float _mm_cvtss_f32(__m128 a){return a.f[0];}
static inline __m128i _mm_castps_si128(__m128 a){return a;}
static inline __m128 _mm_castsi128_ps(__m128i a){return a;}
#define XR_VEC_BIN(name,type,field,count,expr) static inline type name(type a,type b){type r;for(unsigned j=0;j<(count);j++)r.field[j]=(expr);return r;}
XR_VEC_BIN(_mm_add_epi8,__m128i,ub,16,(uint8_t)(a.ub[j]+b.ub[j]))
XR_VEC_BIN(_mm_add_epi16,__m128i,uw,8,(uint16_t)(a.uw[j]+b.uw[j]))
XR_VEC_BIN(_mm_add_epi32,__m128i,u,4,a.u[j]+b.u[j])
XR_VEC_BIN(_mm_sub_epi32,__m128i,u,4,a.u[j]-b.u[j])
XR_VEC_BIN(_mm_mullo_epi16,__m128i,uw,8,(uint16_t)((uint32_t)a.uw[j]*b.uw[j]))
XR_VEC_BIN(_mm_cmpeq_epi32,__m128i,u,4,a.u[j]==b.u[j]?UINT32_MAX:0)
XR_VEC_BIN(_mm_add_pd,__m128d,d,2,a.d[j]+b.d[j])
XR_VEC_BIN(_mm_mul_pd,__m128d,d,2,a.d[j]*b.d[j])
XR_VEC_BIN(_mm_sub_pd,__m128d,d,2,a.d[j]-b.d[j])
XR_VEC_BIN(_mm_div_pd,__m128d,d,2,a.d[j]/b.d[j])
#undef XR_VEC_BIN
static inline __m128i _mm_shuffle_epi32(__m128i a,int imm){return XMM_SHUFFLE(a,a,(uint32_t)imm);}
static inline __m128i _mm_slli_epi32(__m128i a,int n){__m128i r;for(unsigned j=0;j<4;j++)r.u[j]=(unsigned)n>=32?0:a.u[j]<<(unsigned)n;return r;}
static inline __m128i _mm_srli_epi32(__m128i a,int n){__m128i r;for(unsigned j=0;j<4;j++)r.u[j]=(unsigned)n>=32?0:a.u[j]>>(unsigned)n;return r;}
/* Explicit helper for independent synthetic x87 instruction streams.
 * Generated upstream code normally manipulates g_fp_stack/top directly. */
#define fpu_stack g_fp_stack
#define fpu_top g_fp_top
static inline void xr_fld(double v){g_fp_top=(g_fp_top+7)&7;g_fp_stack[g_fp_top]=v;}
static inline double xr_fstp(void){double v=g_fp_stack[g_fp_top];g_fp_top=(g_fp_top+1)&7;return v;}
static inline void xr_fadd(double v){g_fp_stack[g_fp_top]=RECOMP_FP_PC(g_fp_stack[g_fp_top]+v);}
static inline void xr_fmul(double v){g_fp_stack[g_fp_top]=RECOMP_FP_PC(g_fp_stack[g_fp_top]*v);}
#endif
