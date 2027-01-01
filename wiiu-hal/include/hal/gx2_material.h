#ifndef HAL_GX2_MATERIAL_H
#define HAL_GX2_MATERIAL_H
#include <gx2/texture.h>
#include <gx2/sampler.h>
#include <gx2/shaders.h>
#include "hal/texture_bytes.h"
#include "hal/scene3d.h"
#include "hal/gx2_wiiu.h"
typedef struct { GX2Texture texture; GX2Sampler sampler; bool valid,borrowed; uint8_t prepared_levels; } HalGX2Texture;
typedef struct { HalTexImage image; bool morton; } HalTexMipLevel;
/* Owner-thread upload policy, configured before guest texture uploads. */
uint64_t hal_gx2_flush_ticks(void);
bool hal_gx2_refresh_linear(HalGX2Texture *t,const void *src,size_t bytes);
void hal_gx2_expand_bc_uploads(bool enable);
/* Register before submitting draws. On an upload miss, a provider may
 * return tightly packed RGBA matching this exact, linear BC mip. The
 * view remains valid until the next call. Return NULL on any mismatch. */
typedef const uint8_t *(*HalPreparedBC)(const HalTexImage *source,size_t *bytes);
void hal_gx2_set_bc_provider(HalPreparedBC provider);
bool hal_gx2_texture_create_mips(HalGX2Texture *out,const HalTexMipLevel *levels,unsigned count,bool linear_filter);
bool hal_gx2_texture_create(HalGX2Texture *out,const HalTexImage *src,bool linear_filter);
/* A borrowed texture view; destroy the offscreen, not this view. */
bool hal_gx2_offscreen_texture(HalGX2Offscreen *target,HalGX2Texture *view,bool filtered);
/* Cube programs keep t0 for the base material. Their six face
 * samplers occupy a disjoint range from ordinary 2D units 0..3. */
enum { HAL_GX2_FACE_FIRST=4, HAL_GX2_FACE_COUNT=6 };
void hal_gx2_reset_texture_bindings(void);
unsigned hal_gx2_cube_epoch(void);
unsigned hal_gx2_binding_epoch(void);
void hal_gx2_reset_attrib_binding(void);
bool hal_gx2_bind_attrib(const void *base,unsigned bytes,unsigned stride);
bool hal_gx2_prepare_cube(const HalGX2Texture faces[6],bool rewritten);
void hal_gx2_texture_bind(const HalGX2Texture *texture,unsigned unit);
void hal_gx2_texture_destroy(HalGX2Texture *texture);
void hal_gx2_blend(bool enabled);
/* Column-major matrices. GX2SetVertexUniformReg offset is in 32-bit words. */
void hal_mvp_camera(float out[16],SceneCamera c,float aspect);
void hal_mvp_identity(float out[16]);
/* Render-thread override for a verified MatrixBlock shader only. */
void hal_gx2_matrix_swap_shader(const GX2VertexShader *shader);
void hal_gx2_pack_mvp(const GX2VertexShader *shader,void *dst,const float mvp[16]);
bool hal_gx2_mvp_bind(const GX2VertexShader *shader,const char *name,const float mvp[16]);
bool hal_gx2_clip_shader(const GX2VertexShader *shader);
void hal_mvp_transform(float out[4],const float matrix[16],const float position[4]);
void hal_gx2_fix_vertex_semantics(GX2VertexShader *shader);
#endif
