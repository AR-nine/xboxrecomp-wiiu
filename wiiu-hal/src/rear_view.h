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

/* The main viewport preserves homogeneous X, Y and W. Invert those
 * three rows of the world projection, including any off-centre shift.
 * Matching object-local draws then only need one 3x4 change of basis.
 * Never invert the near-singular 24-bit depth row. */
typedef struct { float rows[3][4]; } HalRearTransform;
static inline float hal_rear_dot(const float *a,const float *b){
    return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];
}
static inline void hal_rear_cross(float *d,const float *a,const float *b){
    d[0]=a[1]*b[2]-a[2]*b[1]; d[1]=a[2]*b[0]-a[0]*b[2]; d[2]=a[0]*b[1]-a[1]*b[0];
}
static inline bool hal_rear_basis(HalRearTransform *t,const float rear[16],const float scene[16]){
    float a[3],b[3],c[3];
    hal_rear_cross(a,scene+4,scene+12);
    hal_rear_cross(b,scene+12,scene);
    hal_rear_cross(c,scene,scene+4);
    float det=hal_rear_dot(scene,a);
    if(!(fabsf(det)>.01f&&fabsf(det)<64.f))return false;
    for(unsigned i=0;i<3;i++){
        const float *row=rear+(i==2?12:4*i);
        float *q=t->rows[i];
        q[0]=hal_rear_dot(row,a)/det;
        q[1]=hal_rear_dot(row,b)/det;
        q[2]=hal_rear_dot(row,c)/det;
        q[3]=row[3]-(q[0]*scene[3]+q[1]*scene[7]+q[2]*scene[15]);
        /* Keep triangle winding even when viewport cancellation leaves
         * a left-handed front camera. */
        if(!i&&det<0)for(unsigned k=0;k<4;k++)q[k]=-q[k];
        if(!isfinite(q[3]))return false;
    }
    return true;
}
static inline void hal_rear_transform(const HalRearTransform *t,float out[4],const float in[4],float point){
    float v[]={in[0],in[1],in[3]};
    out[0]=hal_rear_dot(t->rows[0],v)+point*t->rows[0][3];
    out[1]=hal_rear_dot(t->rows[1],v)+point*t->rows[1][3];
    out[3]=hal_rear_dot(t->rows[2],v)+point*t->rows[2][3];
    out[2]=(out[3]-.15f*point)*(500.f/(500.f-.15f));
}
/* The original XYZRHW point has already been expanded into a 40-byte
 * vertex quad. Rotate its centre only. Keep a screen-aligned footprint
 * in the rear view and leave both UV and diffuse attributes intact. */
static inline void hal_rear_sprite(const HalRearTransform *t,float *p){
    float centre[4]={(p[0]+p[20])*.5f,(p[1]+p[21])*.5f,p[2],p[3]};
    float dx=(p[20]-p[0])*.5f/p[3],dy=(p[1]-p[21])*.5f/p[3];
    hal_rear_transform(t,centre,centre,1.f);
    for(unsigned i=0;i<4;i++,p+=10){
        p[0]=centre[0]+((i==1||i==2)?dx:-dx)*centre[3];
        p[1]=centre[1]+(i>=2?-dy:dy)*centre[3];
        p[2]=centre[2];p[3]=centre[3];
    }
}
static inline void hal_rear_object(float out[16],const HalRearTransform *t,const float m[16]){
    for(unsigned j=0;j<4;j++){
        float col[4]={m[j],m[4+j],0,m[12+j]},v[4];
        hal_rear_transform(t,v,col,j==3);
        for(unsigned i=0;i<4;i++)out[i*4+j]=v[i];
    }
}
