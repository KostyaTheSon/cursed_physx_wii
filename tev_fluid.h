#pragma once
#include <gccore.h>

void tevFluidReset();
void tevFluidStep(int frame);
void tevFluidDraw(Mtx view);
void tevFluidToggleVisualizer();
void tevFluidToggleHud();
float tevFluidGetPoolHeight();
void tevFluidUpdateTEV();

void tevFluidDrawHudText(const char* str, float x0, float y0, float sc, u8 r, u8 g, u8 b);
bool tevFluidGetHud();
void tevFluidSetHud(bool show);
