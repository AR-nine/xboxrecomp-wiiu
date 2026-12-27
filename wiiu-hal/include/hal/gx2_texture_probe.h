#ifndef HAL_GX2_TEXTURE_PROBE_H
#define HAL_GX2_TEXTURE_PROBE_H
#include <whb/gfx.h>
#include <gx2r/buffer.h>
#include "hal/gx2_material.h"
typedef struct {
    WHBGfxShaderGroup shader;
    GX2RBuffer vertices;
    HalGX2Texture texture[4];
    bool loaded,ready;
} HalTextureProbe;
bool hal_texture_probe_init(HalTextureProbe *p);
void hal_texture_probe_draw(const HalTextureProbe *p);
void hal_texture_probe_free(HalTextureProbe *p);
#endif
