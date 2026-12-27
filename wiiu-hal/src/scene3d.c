#include "hal/scene3d.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#define PI 3.14159265358979323846f
#define NEAR_Z 0.25f

typedef struct { SceneVec p; float u,v; } Vertex;
typedef struct { float x,y,z,u,v; } CamVertex;
typedef struct { float x,y,q,uq,vq; } PixelVertex;
typedef struct { SceneVec pos,right,up,forward; float fx,cx,cy; } View;

static uint32_t rgba(unsigned r,unsigned g,unsigned b) {return (r<<24)|(g<<16)|(b<<8)|255u;}
static float clampf(float x,float lo,float hi) {return fmaxf(lo,fminf(hi,x));}
static float dot(SceneVec a,SceneVec b) {return a.x*b.x+a.y*b.y+a.z*b.z;}
static SceneVec sub(SceneVec a,SceneVec b) {return (SceneVec){a.x-b.x,a.y-b.y,a.z-b.z};}

bool scene_canvas_init(SceneCanvas *c,unsigned w,unsigned h) {
    if(!c || !w || !h || w>1920 || h>1080)return false;
    *c=(SceneCanvas){w,h,NULL,NULL};
    c->rgba=malloc((size_t)w*h*sizeof *c->rgba);
    c->depth=malloc((size_t)w*h*sizeof *c->depth);
    if(!c->rgba||!c->depth){scene_canvas_free(c);return false;}
    return true;
}
void scene_canvas_free(SceneCanvas *c) {
    free(c->rgba);free(c->depth);*c=(SceneCanvas){0};
}
void scene_world_init(SceneWorld *w) {
    /* Four original procedural textures; RGBA bytes in native big-endian storage. */
    for(unsigned y=0;y<64;y++)for(unsigned x=0;x<64;x++){
        unsigned i=y*64+x;
        bool checker=((x/8)^(y/8))&1;
        bool seam=x<2||y<2;
        w->tex[0][i]=seam?rgba(34,44,50):checker?rgba(99,112,117):rgba(76,90,97);
        w->tex[1][i]=(x%16<2||y%16<2)?rgba(31,56,72):checker?rgba(88,179,210):rgba(46,136,170);
        w->tex[2][i]=(x%16<2||y%16<2)?rgba(93,56,27):checker?rgba(222,162,71):rgba(185,115,43);
        w->tex[3][i]=((x+y)%16<4)?rgba(243,219,144):rgba(102,132,100);
    }
}
void scene_camera_move(SceneCamera *c,float strafe,float advance,float turn,float tilt,float dt) {
    float sy=sinf(c->yaw),cy=cosf(c->yaw);
    c->pos.x=clampf(c->pos.x+(strafe*cy+advance*sy)*dt*5.0f,-18,18);
    c->pos.z=clampf(c->pos.z+(-strafe*sy+advance*cy)*dt*5.0f,-18,18);
    c->yaw=remainderf(c->yaw+turn*dt*1.8f,2*PI);
    c->pitch=clampf(c->pitch+tilt*dt*1.4f,-0.95f,0.95f);
}
SceneCamera scene_camera_rear(SceneCamera c){c.yaw=remainderf(c.yaw+PI,2*PI);return c;}

static View view_make(SceneCamera cam,unsigned w,unsigned h) {
    float sy=sinf(cam.yaw),cy=cosf(cam.yaw),sp=sinf(cam.pitch),cp=cosf(cam.pitch);
    return (View){cam.pos,{cy,0,-sy},{-sy*sp,cp,-cy*sp},{sy*cp,sp,cy*cp},
        (float)h*.5f/tanf(cam.fov*.5f),(float)w*.5f,(float)h*.5f};
}
static CamVertex to_cam(View v,Vertex p){
    SceneVec d=sub(p.p,v.pos);
    return (CamVertex){dot(d,v.right),dot(d,v.up),dot(d,v.forward),p.u,p.v};
}
static CamVertex lerp(CamVertex a,CamVertex b,float t) {
    return (CamVertex){a.x+(b.x-a.x)*t,a.y+(b.y-a.y)*t,a.z+(b.z-a.z)*t,
        a.u+(b.u-a.u)*t,a.v+(b.v-a.v)*t};
}
static PixelVertex project(View v,CamVertex a) {
    float q=1.0f/a.z;
    return (PixelVertex){v.cx+a.x*v.fx*q,v.cy-a.y*v.fx*q,q,a.u*q,a.v*q};
}
static float edge(float ax,float ay,float bx,float by,float px,float py){
    return (bx-ax)*(py-ay)-(by-ay)*(px-ax);
}
static uint32_t shade(uint32_t color,unsigned l) {
    return rgba(((color>>24)&255)*l/255,((color>>16)&255)*l/255,((color>>8)&255)*l/255);
}
static void raster(SceneCanvas *c,PixelVertex a,PixelVertex b,PixelVertex d,const uint32_t *tex,unsigned light) {
    float area=edge(a.x,a.y,b.x,b.y,d.x,d.y);
    if(fabsf(area)<.0001f)return;
    float mnx=fmaxf(0,floorf(fminf(a.x,fminf(b.x,d.x))));
    float mny=fmaxf(0,floorf(fminf(a.y,fminf(b.y,d.y))));
    float mxx=fminf((float)c->w-1,ceilf(fmaxf(a.x,fmaxf(b.x,d.x))));
    float mxy=fminf((float)c->h-1,ceilf(fmaxf(a.y,fmaxf(b.y,d.y))));
    if(mnx>mxx||mny>mxy)return;
    int x0=(int)mnx,y0=(int)mny,x1=(int)mxx,y1=(int)mxy;
    float ia=1.0f/area;
    /* Screen-space barycentrics, then perspective-correct UV and inverse Z. */
    float sx0=-(d.y-b.y)*ia,sx1=-(a.y-d.y)*ia,sy0=(d.x-b.x)*ia,sy1=(a.x-d.x)*ia;
    float row0=edge(b.x,b.y,d.x,d.y,x0+.5f,y0+.5f)*ia;
    float row1=edge(d.x,d.y,a.x,a.y,x0+.5f,y0+.5f)*ia;
    for(int y=y0;y<=y1;y++,row0+=sy0,row1+=sy1) {
        float l0=row0,l1=row1;
        for(int x=x0;x<=x1;x++,l0+=sx0,l1+=sx1) {
            float l2=1.0f-l0-l1;
            if(l0<0||l1<0||l2<0)continue;
            float q=l0*a.q+l1*b.q+l2*d.q;
            size_t idx=(size_t)y*c->w+(unsigned)x;
            if(q<=c->depth[idx])continue;
            float z=1.0f/q;
            unsigned tx=(unsigned)floorf((l0*a.uq+l1*b.uq+l2*d.uq)*z*64.0f)&63u;
            unsigned ty=(unsigned)floorf((l0*a.vq+l1*b.vq+l2*d.vq)*z*64.0f)&63u;
            c->depth[idx]=q;
            c->rgba[idx]=shade(tex[ty*64u+tx],light);
        }
    }
}
static void tri(SceneCanvas *c,View view,Vertex a,Vertex b,Vertex d,const uint32_t *tex,unsigned light) {
    CamVertex in[3]={to_cam(view,a),to_cam(view,b),to_cam(view,d)},out[4];
    unsigned n=0;
    for(unsigned i=0;i<3;i++){
        CamVertex p=in[i],q=in[(i+1)%3];
        bool ip=p.z>=NEAR_Z,iq=q.z>=NEAR_Z;
        if(ip)out[n++]=p;
        if(ip!=iq){
            CamVertex v=lerp(p,q,(NEAR_Z-p.z)/(q.z-p.z));
            v.z=NEAR_Z;out[n++]=v;
        }
    }
    for(unsigned i=1;i+1<n;i++)raster(c,project(view,out[0]),project(view,out[i]),project(view,out[i+1]),tex,light);
}
static void quad(SceneCanvas *c,View v,SceneVec a,SceneVec b,SceneVec d,SceneVec e,float uv,const uint32_t *tex,unsigned light){
    Vertex p={a,0,0},q={b,uv,0},r={d,uv,uv},s={e,0,uv};
    tri(c,v,p,q,r,tex,light);tri(c,v,p,r,s,tex,light);
}
static void cube(SceneCanvas *c,View v,float x,float y,float z,float sx,float sy,float sz,const uint32_t *tex){
    SceneVec a={x,y,z},b={x+sx,y,z},d={x+sx,y+sy,z},e={x,y+sy,z};
    SceneVec f={x,y,z+sz},g={x+sx,y,z+sz},h={x+sx,y+sy,z+sz},i={x,y+sy,z+sz};
    /* Different light per face, both sides visible for the diagnostic. */
    quad(c,v,a,b,d,e,1,tex,210);quad(c,v,g,f,i,h,1,tex,175);
    quad(c,v,f,a,e,i,1,tex,192);quad(c,v,b,g,h,d,1,tex,235);
    quad(c,v,e,d,h,i,1,tex,255);quad(c,v,f,g,b,a,1,tex,130);
}
void scene_render(const SceneWorld *w,SceneCanvas *c,SceneCamera cam,bool grid) {
    View v=view_make(cam,c->w,c->h);
    for(unsigned y=0;y<c->h;y++){
        unsigned t=255u*y/c->h;
        uint32_t color=rgba(24+t/5,48+t/5,77+t/4);
        for(unsigned x=0;x<c->w;x++){
            size_t p=(size_t)y*c->w+x;c->rgba[p]=color;c->depth[p]=0;
        }
    }
    if(grid)quad(c,v,(SceneVec){-22,0,-22},(SceneVec){22,0,-22},(SceneVec){22,0,22},(SceneVec){-22,0,22},22,w->tex[0],255);
    else quad(c,v,(SceneVec){-22,0,-22},(SceneVec){22,0,-22},(SceneVec){22,0,22},(SceneVec){-22,0,22},1,w->tex[3],120);
    /* A geometric sculpture garden, with different landmarks in both directions. */
    for(int i=-2;i<=2;i++){
        cube(c,v,(float)i*3.6f-0.5f,0,5.5f+(float)(i*i)*.35f,1.1f,2.4f+(float)(2-abs(i))*.4f,1.1f,w->tex[1]);
        cube(c,v,(float)i*3.6f-0.5f,0,-7.2f-(float)(i*i)*.35f,1.1f,1.1f+(float)abs(i)*.9f,1.1f,w->tex[2]);
    }
    cube(c,v,-5.0f,0,1.2f,2.0f,1.4f,2.0f,w->tex[3]);
    cube(c,v,3.5f,0,-1.0f,2.0f,1.9f,2.0f,w->tex[3]);
    cube(c,v,-3.5f,3.2f,8.4f,7.0f,.5f,.7f,w->tex[2]);
}
static void rect(SceneCanvas *c,int x,int y,int w,int h,uint32_t color){
    for(int j=y;j<y+h;j++)if(j>=0&&j<(int)c->h)
        for(int i=x;i<x+w;i++)if(i>=0&&i<(int)c->w)c->rgba[(size_t)j*c->w+(unsigned)i]=color;
}
void scene_overlay(SceneCanvas *c,bool grid,float fov){
    /* Original touch diagnostic: left toggle, right FOV slider. */
    int y=(int)c->h-28,sw=(int)c->w-102;
    rect(c,0,y,(int)c->w,28,rgba(22,30,39));
    rect(c,8,y+5,66,18,grid?rgba(92,181,154):rgba(97,106,119));
    /* Draw a grid icon. */
    for(int i=0;i<3;i++){rect(c,29+i*7,y+8,1,12,rgba(15,38,43));rect(c,29,y+8+i*5,15,1,rgba(15,38,43));}
    rect(c,85,y+13,sw,2,rgba(104,120,140));
    float t=clampf((fov-.70f)/.65f,0,1);
    rect(c,85,y+12,(int)(sw*t),4,rgba(105,201,225));
    rect(c,83+(int)(sw*t),y+7,5,14,rgba(240,246,253));
}
bool scene_selftest(const SceneWorld *w){
    SceneCanvas a={0},b={0};bool ok=scene_canvas_init(&a,64,36)&&scene_canvas_init(&b,64,36);
    if(ok){
        SceneCamera c={{0,1.8f,0},0,-.08f,1.1f};
        scene_render(w,&a,c,true);scene_render(w,&b,scene_camera_rear(c),true);
        unsigned da=0,db=0,distinct=0;
        for(unsigned i=0;i<64*36;i++){da+=a.depth[i]>0;db+=b.depth[i]>0;distinct+=a.rgba[i]!=b.rgba[i];}
        ok=da>100&&db>100&&distinct>100;
    }
    scene_canvas_free(&a);scene_canvas_free(&b);return ok;
}
