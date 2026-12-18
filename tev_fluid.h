#pragma once
#include <gccore.h>

void tevFluidReset();
void tevFluidStep(int frame);
void tevFluidDraw(Mtx view);
void tevFluidToggleVisualizer();
void tevFluidToggleHud();
float tevFluidGetPoolHeight();
void tevFluidUpdateTEV();
