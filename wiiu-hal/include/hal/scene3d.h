#ifndef HAL_SCENE3D_H
#define HAL_SCENE3D_H
#include <stdbool.h>
#include <stdint.h>
typedef struct { float x,y,z; } SceneVec;
typedef struct { SceneVec pos; float yaw,pitch,fov; } SceneCamera;
typedef struct { unsigned w,h; uint32_t *rgba; float *depth; } SceneCanvas;
typedef struct { uint32_t tex[4][64*64]; } SceneWorld;
bool scene_canvas_init(SceneCanvas *c,unsigned w,unsigned h);
void scene_canvas_free(SceneCanvas *c);
void scene_world_init(SceneWorld *w);
void scene_camera_move(SceneCamera *c,float strafe,float advance,float turn,float tilt,float dt);
SceneCamera scene_camera_rear(SceneCamera c);
void scene_render(const SceneWorld *w,SceneCanvas *c,SceneCamera cam,bool grid);
void scene_overlay(SceneCanvas *c,bool grid,float fov);
bool scene_selftest(const SceneWorld *w);
#endif
