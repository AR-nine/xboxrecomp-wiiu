#ifndef HAL_NV2A_GX2_H
#define HAL_NV2A_GX2_H
#include <gx2r/buffer.h>
#include <whb/gfx.h>
#include "hal/gx2_material.h"
#include "hal/gx2_wiiu.h"
typedef enum { HAL_NV_TRIANGLES, HAL_NV_TRIANGLE_STRIP } HalNvPrimitive;
typedef struct { float pos[4],uv[2],color[4]; } HalNvVertex;
typedef struct {
    GX2RBuffer vertices,indices;
    uint32_t vertex_count,index_count,index_size;
} HalNvMesh;
typedef struct {
    bool depth_test,depth_write,blend,alpha_test;
    GX2CompareFunction depth_compare,alpha_compare;
    float alpha_ref;
    HalNvPrimitive primitive;
    const HalGX2Texture *texture;
    unsigned sampler_slot;
    bool guest_clip;
    uint32_t clip_x,clip_y,clip_w,clip_h,source_w,source_h,color_keep;
} HalNvDrawState;
/* Canonical decoded packet: 10 little-endian IEEE float32 values per vertex
 * (position4/UV2/color4), optional 16/32-bit LE index list; no guest pointers. */
bool hal_nv2a_mesh_upload(HalNvMesh *out,const void *vertices,size_t bytes,uint32_t vertex_count,
                          const void *indices,size_t index_bytes,uint32_t index_count,unsigned index_size);
void hal_nv2a_mesh_destroy(HalNvMesh *mesh);
bool hal_nv2a_draw(const HalNvMesh *mesh,const WHBGfxShaderGroup *shader,const HalNvDrawState *state,const float mvp[16]);
void hal_nv2a_clear(HalView view,bool color,bool depth,const float rgba[4],float depth_value);
bool hal_nv2a_frame(HalFramePlan plan,HalDrawView draw,HalDrawOverlay overlay,void *context);
#endif
