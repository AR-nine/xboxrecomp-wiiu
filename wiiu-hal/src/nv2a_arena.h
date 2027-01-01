#pragma once
#include <string.h>
#include "hal/nv2a_gx2.h"
/* Private entry point for the producer's aligned MeshRun views.
 * External meshes must enter via hal_nv2a_draw_stream. */
bool hal_nv2a_draw_aligned(const HalNvMesh *,const WHBGfxShaderGroup *,
                          const HalNvDrawState *,const float mvp[16],
                          unsigned stride,bool *rebound,bool pass);
void hal_nv2a_end_scissor(void);

/* Map a side of the live environment cube onto a horizontal 90 degree
 * auxiliary camera. At 16:9 the top and bottom cannot enter the frustum.
 * Clip at each side boundary before submitting to avoid W=0 corners. */
static inline bool hal_rear_quad(unsigned face,float fx,float fz,HalNvVertex out[4]){
    if(face>5||face==2||face==3)return false;
    float nx=face==0?1:face==1?-1:0,nz=face==4?1:face==5?-1:0;
    float forward=nx*fx+nz*fz,right=nx*fz-nz*fx;
    if(!(forward>0.f))return false;
    /* x(s)=right+s*forward, w(s)=forward-s*right, -w <= x <= w. */
    float l=-1,r=1;
    if(right<0)l=-(forward+right)/(forward-right);
    if(right>0)r=(forward-right)/(forward+right);
    for(unsigned i=0;i<4;i++){
        float s=i&1?r:l,w=forward-s*right;
        out[i]=(HalNvVertex){.pos={right+s*forward,i<2?16.f/9:-16.f/9,.5f*w,w},
                             .uv={.5f*(1+s),i>=2},.color={1,1,1,1}};
    }
    return true;
}

/* Screen-space correction for the original centred 640x448 aperture.
 * Crop exactly once, at final resolve. The HUD and 3D use the same UVs.
 * Never change offscreen texture coordinates or the shadow viewport. */
static inline bool hal_nv2a_safe_area(const HalNvDrawState *s){
    return s->guest_clip && s->source_w==640 && s->source_h==480 &&
           s->clip_x==0 && s->clip_y==16 && s->clip_w==640 && s->clip_h==448;
}
static inline float hal_nv2a_present_v(float edge,bool safe){
    const float projection=480.f/448.f;
    return safe?.5f+(edge-.5f)/projection:edge;
}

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
