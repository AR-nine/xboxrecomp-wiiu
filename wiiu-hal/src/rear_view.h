#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <whb/gfx.h>

/* WHBGfxInit already allocates an independent color + depth pair for
 * GX2_SCAN_TARGET_DRC. Borrow it during BeginRenderDRC..FinishRenderDRC
 * only. In particular never alias the TV depth or allocate a third pair. */
enum { REAR_W=854, REAR_H=480 };
static inline bool hal_rear_target(void){
    GX2ColorBuffer *c=WHBGfxGetDRCColourBuffer(),*tv=WHBGfxGetTVColourBuffer();
    GX2DepthBuffer *d=WHBGfxGetDRCDepthBuffer(),*z=WHBGfxGetTVDepthBuffer();
    return c&&tv&&d&&z&&c->surface.image&&d->surface.image&&
        c->surface.width==REAR_W&&c->surface.height==REAR_H&&
        d->surface.width==REAR_W&&d->surface.height==REAR_H&&
        c->surface.image!=tv->surface.image&&d->surface.image!=z->surface.image&&
        c->surface.image!=d->surface.image;
}

/* Row-major DP4, positive forward W, 90 degree horizontal FOV, 0..W
 * depth. The heading is the negative of the player's forward axis.
 * Displace the eye along that heading past the back of the vehicle. */
static inline bool hal_rear_camera(float m[16],uint32_t heading,const float car[3]){
    float x=(int16_t)(heading>>16),z=(int16_t)heading;
    float len=x*x+z*z;
    if(!len||!isfinite(car[0])||!isfinite(car[1])||!isfinite(car[2]))return false;
    float s=1.f/sqrtf(len);x*=s;z*=s;
    const float vertical=(float)REAR_W/REAR_H;
    m[0]=z;m[1]=0;m[2]=-x;m[3]=x*car[2]-z*car[0];
    m[4]=0;m[5]=vertical;m[6]=0;m[7]=-vertical*(car[1]+1.55f);
    m[12]=x;m[13]=0;m[14]=z;m[15]=-(x*car[0]+z*car[2]+2.65f);
    const float a=500.f/(500.f-.15f);
    for(unsigned i=0;i<4;i++)m[8+i]=a*m[12+i];
    m[11]-=.15f*a;
    return true;
}
