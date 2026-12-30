#pragma once
/* NV2A DP4 rows followed by viewport MUL/RCC and MAD. Cancel the
 * perspective divide algebraically so GX2 clips signed W exactly once. */
static inline void hal_kelvin_clip_rows(float dst[16],const float r[4][4],
        const float scale[4],const float offset[4],float width,float height,float depth){
    for(unsigned k=0;k<4;k++){
        float w=r[3][k];
        dst[k]=(scale[0]*r[0][k]+offset[0]*w)*(2.f/width)-w;
        dst[4+k]=w-(scale[1]*r[1][k]+offset[1]*w)*(2.f/height);
        dst[8+k]=(scale[2]*r[2][k]+offset[2]*w)/depth;
        dst[12+k]=w;
    }
}
static inline float hal_kelvin_dp4(const float *r,const float *v){
    return r[0]*v[0]+r[1]*v[1]+r[2]*v[2]+r[3]*v[3];
}
static inline void hal_kelvin_clip(float out[4],const float rows[16],const float pos[4]){
    for(unsigned j=0;j<4;j++)out[j]=hal_kelvin_dp4(rows+4*j,pos);
}
