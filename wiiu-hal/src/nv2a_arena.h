#pragma once
#include <string.h>
#include "hal/nv2a_gx2.h"
/* Private entry point for the producer's aligned MeshRun views.
 * External meshes must enter via hal_nv2a_draw_stream. */
bool hal_nv2a_draw_aligned(const HalNvMesh *,const WHBGfxShaderGroup *,
                          const HalNvDrawState *,const float mvp[16],
                          unsigned stride,bool *rebound);

/* Already validated by hal_nv2a_draw_aligned. Preserve outward rounding
 * when fitting a guest clip to a differently sized scan buffer. */
static inline HalNvRect hal_nv2a_scissor(const HalNvDrawState *s,HalNvRect view){
    if(s->clip_w==s->source_w&&s->clip_h==s->source_h)return view;
    if(view.w==s->source_w&&view.h==s->source_h)
        return (HalNvRect){view.x+s->clip_x,view.y+s->clip_y,s->clip_w,s->clip_h};
    unsigned x=(uint64_t)s->clip_x*view.w/s->source_w;
    unsigned y=(uint64_t)s->clip_y*view.h/s->source_h;
    unsigned r=((uint64_t)(s->clip_x+s->clip_w)*view.w+s->source_w-1)/s->source_w;
    unsigned b=((uint64_t)(s->clip_y+s->clip_h)*view.h+s->source_h-1)/s->source_h;
    return (HalNvRect){view.x+x,view.y+y,r-x,b-y};
}

/* Own the native bits. Draw records are recycled after presentation.
 * A failed submission disarms the entire stream cache, including this key. */
typedef struct { unsigned words; float matrix[16],light[48]; } HalNvVertexKey;
static inline bool hal_nv2a_vertex_update(HalNvVertexKey *key,bool same_vs,
                                         const float *matrix,const float *light){
    if(!matrix){key->words=0;return false;}
    unsigned words=light?64:16;
    if(same_vs&&key->words==words&&!memcmp(key->matrix,matrix,sizeof key->matrix)&&
       (!light||!memcmp(key->light,light,sizeof key->light)))return false;
    memcpy(key->matrix,matrix,sizeof key->matrix);
    if(light)memcpy(key->light,light,sizeof key->light);
    key->words=words;
    return true;
}
typedef struct { bool valid; float values[19*4]; } HalNvPixelKey;
static inline bool hal_nv2a_pixel_update(HalNvPixelKey *key,bool same_shader,const float *f){
    if(!f){key->valid=false;return false;}
    if(same_shader&&key->valid&&!memcmp(key->values,f,sizeof key->values))return false;
    memcpy(key->values,f,sizeof key->values);
    key->valid=true;
    return true;
}
