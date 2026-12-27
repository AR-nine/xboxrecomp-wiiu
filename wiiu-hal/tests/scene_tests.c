#include "hal/scene3d.h"
#include <stdio.h>
static SceneWorld world;
int main(void){
    scene_world_init(&world);
    if(!scene_selftest(&world))return 1;
    SceneCanvas c={0};
    if(!scene_canvas_init(&c,320,180))return 2;
    SceneCamera cam={{0,1.8f,0},0,-.08f,1.1f};
    scene_render(&world,&c,cam,true);
    uint32_t previous=c.rgba[179u*320];
    float depth=c.depth[179u*320];
    scene_overlay(&c,true,1.1f);
    bool ok=c.rgba[179u*320]!=previous && c.depth[179u*320]==depth;
    scene_canvas_free(&c);
    if(!ok)return 3;
    puts("Scene tests passed");
    return 0;
}
