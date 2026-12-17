#pragma once
#include <gccore.h>

void gxVideoInit();
void gxVideoSet3D(Mtx view);
void gxVideoSetOrtho(f32 width, f32 height);
void gxVideoSwapBuffers();
f32  gxVideoGetAspect();
