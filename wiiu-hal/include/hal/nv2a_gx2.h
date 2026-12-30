#ifndef HAL_NV2A_GX2_H
#define HAL_NV2A_GX2_H
#include <gx2r/buffer.h>
#include <whb/gfx.h>
#include "hal/gx2_material.h"
#include "hal/gx2_wiiu.h"
#include <string.h>

/* Unlike vertex attributes, Kelvin's std140 constant loads have no
 * fetch-shader endian selector. Serialize each float once for Latte. */
static inline void hal_nv2a_pixel_constants(uint32_t *dst,const float *src,unsigned words){
    for(unsigned i=0;i<words;i++){
        uint32_t x;memcpy(&x,src+i,4);
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        x=__builtin_bswap32(x);
#endif
        dst[i]=x;
    }
}
void hal_nv2a_identity_override(const GX2VertexShader *source,const GX2VertexShader *variant);
typedef struct { unsigned x,y,w,h; } HalNvRect;
static inline HalNvRect hal_nv2a_fit_480(unsigned w,unsigned h){
    unsigned unit=w/4<h/3?w/4:h/3;
    return (HalNvRect){(w-4*unit)/2,(h-3*unit)/2,4*unit,3*unit};
}
typedef enum { HAL_NV_TRIANGLES, HAL_NV_TRIANGLE_STRIP, HAL_NV_LINES, HAL_NV_POINTS } HalNvPrimitive;
typedef struct { float pos[4],uv[2],color[4],uv_extra[3][2],secondary[4]; } HalNvVertex;
typedef struct {
    GX2RBuffer vertices,indices;
    uint32_t vertex_count,index_count,index_size;
} HalNvMesh;
typedef struct {
    GX2BlendMode src,dst,src_alpha,dst_alpha;
    GX2BlendCombineMode equation;
    uint32_t constant_argb;
} HalNvBlend;
/* Pure translation used both at command capture and in contract tests. */
bool hal_nv2a_blend_decode(uint32_t src,uint32_t dst,uint32_t equation,uint32_t argb,HalNvBlend *out);
typedef struct {
    bool depth_test,depth_write,blend,alpha_test;
    GX2CompareFunction depth_compare,alpha_compare;
    float alpha_ref;
    bool guest_blend;
    HalNvBlend blend_state;
    HalNvPrimitive primitive;
    float point_size; /* in guest pixels */
    GX2FrontFace front_face;
    bool cull_front,cull_back;
    const HalGX2Texture *texture;
    unsigned sampler_slot;
    const HalGX2Texture *extra_texture[6];
    unsigned extra_count;
    const float *lighting; /* 12 vec4 following the clip matrix */
    const float *combiner_factors; /* 19 vec4, native floats */
    bool guest_clip,fit_display;
    bool probe_coverage; /* private target only, force covered pixels white */
    bool probe_state; /* first diagnostic draw only */
    uint32_t clip_x,clip_y,clip_w,clip_h,source_w,source_h,color_keep;
} HalNvDrawState;
/* Canonical decoded packet: 10 little-endian IEEE float32 values per vertex
 * (position4/UV2/color4), optional 16/32-bit LE index list; no guest pointers. */
bool hal_nv2a_mesh_upload(HalNvMesh *out,const void *vertices,size_t bytes,uint32_t vertex_count,
                          const void *indices,size_t index_bytes,uint32_t index_count,unsigned index_size);
bool hal_nv2a_mesh_upload_extended(HalNvMesh *out,const void *vertices,size_t bytes,uint32_t vertex_count,
    const void *indices,size_t index_bytes,uint32_t index_count,unsigned index_size);
void hal_nv2a_mesh_destroy(HalNvMesh *mesh);
bool hal_nv2a_draw(const HalNvMesh *mesh,const WHBGfxShaderGroup *shader,const HalNvDrawState *state,const float mvp[16]);
/* Borrowed native stream. Vertex buffer count is in bytes. The caller
 * invalidates once per run and owns its storage until the frame fence. */
bool hal_nv2a_draw_stream(const HalNvMesh *mesh,const WHBGfxShaderGroup *shader,
                          const HalNvDrawState *state,const float mvp[16],
                          unsigned stride,bool *rebound);
void hal_nv2a_clear(HalView view,bool color,bool depth,const float rgba[4],float depth_value);
bool hal_nv2a_frame(HalFramePlan plan,HalDrawView draw,HalDrawOverlay overlay,void *context);
#endif
