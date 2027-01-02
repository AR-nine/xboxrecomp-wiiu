#ifndef HAL_XBOXRECOMP_ADAPTER_H
#define HAL_XBOXRECOMP_ADAPTER_H
#include "hal/nv2a_gx2.h"
#include "hal/media_controls.h"
/* Guest reader copies bytes (not native words) and checks the complete span. */
typedef bool (*HalGuestRead)(void *context,uint32_t address,void *dst,size_t count);
typedef struct {
    void *context;
    HalGuestRead read;
    unsigned width,height; /* source viewport, screen-space input */
    bool probe_frames; /* diagnostic readback, up to four draws */
    const WHBGfxShaderGroup *shader; /* borrowed, owner thread */
    /* Optional checked read-only mapping, used synchronously on the producer.
     * Return NULL for segmented data or to request the regular copying path. */
    const uint8_t *(*read_span)(void *context,uint32_t address,size_t count);
} HalXrNvConfig;
typedef struct {uint32_t accepted,rejected,frames,dropped,render_errors,draws_presented,first_reject,last_reject,reject_detail,rc_words[15],probe_attempts,probe_ok,queue_depth,queue_peak,queue_overflow,yuv_draws_presented,linear_samples,linear_zero_alpha,linear_nonblack,linear_format,linear_opaque,texture_hits,texture_uploads,texture_refreshes,texture_snapshot_hits,texture_fail_reason,texture_fail_format,texture_fail_width,texture_fail_height,texture_fail_offset,texture_fail_frame_bytes,offscreen_passes,offscreen_samples,four_submitted,four_presented,alias_reason,alias_addr,alias_width,alias_height,alias_pitch,alias_format,alias_byte,rt_failure[10],opaque_rt_binds,scene_resolves,clip_diffuse,matrix_draws,matrix_vertices,lit_vertices,fog_vertices,projected_draws,seed_hits,seed_misses,rt_reused,rt_preserved,rt_reseeds,rt_feedback,cube_groups,cube_rebinds,cube_deferred,cube_hits,arena_draws,attrib_binds,arena_flushes,hd_scene,hd_display;HalGX2Probe probe;} HalXrNvStats;
/* Start/stop only with executor stopped. Pump on GX2 owner thread. */
bool hal_xr_projected_load(WHBGfxShaderGroup *);
bool hal_xr_guest_fetch_load(WHBGfxShaderGroup *,unsigned);
bool hal_xr_guest_fetch_ready(unsigned);
bool hal_xr_stream32_load(WHBGfxShaderGroup *);
bool hal_xr_stream32_rgba_load(WHBGfxShaderGroup *);
bool hal_xr_raster_load(WHBGfxShaderGroup *,bool extended);
bool hal_xr_skin_load(WHBGfxShaderGroup *);
/* Producer only. Returns an uncommitted preview valid until the next
 * reservation, submission or flip. A NULL result requests staging. */
uint32_t *hal_xr_stream32_reserve(unsigned vertices,unsigned indices);
uint32_t *hal_xr_stream80_reserve(unsigned vertices,unsigned indices);
bool hal_xr_lighting_load(WHBGfxShaderGroup *);
bool hal_xr_matrix_load(WHBGfxShaderGroup *,bool extended);
/* Match the bundled scene program, not arbitrary port-defined uniform blocks. */
bool hal_xr_scene_matrix(const GX2VertexShader *source);
/* Borrowed scene descriptor. Its program is static and its metadata
 * remains owned by the original group. */
const GX2VertexShader *hal_xr_identity_variant(const GX2VertexShader *source);
const GX2VertexShader *hal_xr_center_variant(const GX2VertexShader *source);
bool hal_xr_whb_scene(WHBGfxShaderGroup *out);
bool hal_xr_yuv_shader_load(WHBGfxShaderGroup *out);
bool hal_xr_yuv420_consumed(unsigned width,unsigned height);
bool hal_xr_yuv420_publish(uint32_t dst,unsigned width,unsigned height,unsigned pitch,const uint8_t *const planes[3]);
bool hal_xr_shader_load(WHBGfxShaderGroup *out);
bool hal_xr_four_shader_load(WHBGfxShaderGroup *out,unsigned variant);
void hal_xr_shader_free(WHBGfxShaderGroup *group);
bool hal_xr_nv2a_register(const HalXrNvConfig *config);
void hal_xr_nv2a_unregister(void);
bool hal_xr_nv2a_present(HalFramePlan plan,HalDrawView additional,HalDrawOverlay overlay,void *context);
HalXrNvStats hal_xr_nv2a_stats(void);
/* Set once before APU startup. Mutex serialises APU and host callers. */
void hal_xr_audio_prepare(void);
void hal_xr_audio_pump(void);
/* Transport belongs to the external title; soundtrack.h only manages the
 * library and stream handles. Callbacks are invoked on UI/owner thread. */
void hal_xr_audio_set_transport(const HalMediaCallbacks *transport);
HalMediaCallbacks hal_xr_audio_media_callbacks(void);
/* Real soundtrack metadata API; no implicit scan or music playback. */
bool hal_xr_soundtrack_info(char *dir,size_t cap,int *soundtracks,int *songs);
#endif
